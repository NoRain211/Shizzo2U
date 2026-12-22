# 2v2 Tag lobbies: implementation plan

Status: design plan, not implemented. Nothing here is a shipped feature.
Addresses and game functions below come from the existing bring-up notes and
static analysis of `/DOA2.xbe`; items marked **verify** need a Ghidra pass or
a live build before they are relied on.

## Goal

Let four players fight a 2v2 Tag match in one DOA2U fight, with two human
players per team, both:

- **Offline:** four local controllers on one PC, using DOA2U's own 4-player
  Tag path, plus optional CPU seats.
- **Online:** four accounts in a DOA ONLINE lobby, arranged as two teams of
  two, with a rotating bench, host-controlled team/pick setup, rollback
  netcode over four input streams, rematch and rotation.

The tag format follows DOA2U's engine rules: each side has two characters,
one active at a time, the partner tags in, and in 4P Tag each human controls
one of their team's two characters.

## Decisions

- **8-slot lobby with bench.** The existing 8-slot DOA ONLINE session stays
  the roster authority. Four seats are the active match (Team A: A1/A2,
  Team B: B1/B2); the other four slots are bench. The bench rotates in
  between matches.
- **One account per client in v1.** Four runners with four accounts. A
  client with two local pads (two humans sharing one PC) is a later
  extension; the lobby/seat model keeps a player-per-XUID assumption.
- **Host is the match hub** and must occupy one of the four active seats to
  start a match in v1. A benched host can still manage seats/picks/rotation
  but cannot start the next match until seated. (Matching the retail lobby,
  the lobby host is slot 0; host migration still applies between matches.)
- **Existing 1v1 Live stays untouched.** Single Battle, Live Tag, Live Team
  Battle and all current rollback code keep their existing two-player path.
  2v2 uses a separate 4-player session path selected only by the 2v2 lobby.
- **Host-hub topology.** Each of the three non-host clients has one rollback
  link to the host. The host gathers the four pads, broadcasts bundles, and
  decides the canonical frame. No mesh and no matchmaker pairing redesign:
  lobby members can already CONNECT/punch/relay to each other, including
  same-session members (`docs/matchmaking.md`).
- **No retail 4-player lockstep fallback.** Retail lockstep is two-sided.
  If the 4-player session cannot continue (desync, save on a mispredicted
  frame, failed rewind), the match ends and returns to the lobby. The
  existing two-player fallback path is untouched for 1v1.
- **Disconnects.** A non-host player who goes silent is replaced by a
  deterministic neutral pad at an agreed confirmed frame, and the match
  continues with three players (CPU takeover is deferred; see Risks). A host
  disconnect ends the match; the remaining lobby uses the existing host
  migration path and returns to Forming.
- **No online CPU seats in v1.** Offline can fill an empty seat with the
  game's CPU; online 2v2 requires four humans (CPU AI's CRT `_rand()` is not
  synced across peers today).

## What exists and what it gives us

### Offline 4P Tag (game-owned code)

DOA2U already contains the local 2-humans-per-side Tag path:

- `g_side_has_two_human_pads` (`0x878398`, 2 bytes, one per side) marks a
  side with two human pads.
- `g_player_pad_index` (`0x8a56dc`) maps the four player input slots to
  `g_pad_state` slots; `fight_copy_player_pads` (`0xda080`) copies each into
  the four input blocks at `g_player_pads` (`0x87d260`, 4 x `0x30` bytes).
- Frontend/select functions that assemble 4-player sides:
  `frontend_assign_confirming_pad_side` (`0x1384f0`),
  `select_player_finished_picking` (`0x1202f0`),
  `select_state_apply_preset_picks` (`0x11f830`),
  `select_mode9_no_side_has_two_pads` (`0x11f270`),
  `frontend_normal_tag_confirm` (`0x1389f0`),
  `frontend_mode_to_game_mode` (`0x135e60`),
  `game_mode_to_frontend_mode` (`0x134400`), and `FUN_001383a0` (builds the
  pad-to-side table from the select pads and sets the two-human-pad flags).
- `battle_set_side_human` (`0xd8f60`), `battle_assign_pad_to_side`
  (`0xd8e80`) and `battle_reset_pad_sides` (`0xd9f80`) own the side/pad
  mapping. `g_match_side_setup` (`0x87ae30`, `0x94` per side) is the
  per-side human flag the fight and seed hooks already read.
- Game modes `0xd`/`0xe` and frontend mode 9 take the two-pad-side branch in
  select code. The exact menu entry and match-start call sequence for offline
  4P Tag are **verify** in M0.
- The port already supports four input ports (`RECOMP_INPUT_PORT_COUNT = 4`)
  and shows P1-P4 in PC Settings.

What the port does not yet have: a verified 4-pad Tag run, or a way to load
that fight from the 2v2 lobby with chosen characters/costumes/stage.

### DOA ONLINE lobby and transport

- `g_session_players` (`0xf096f8`, 8 slots x `0x5e`, XUID at `+0x24`) and
  `g_session_player_count` (`0xf099ec`) are the game's roster; host is slot
  0. The host broadcasts type-10 roster datagrams and `live_xapi.c` reports
  the member list to the matchmaker (`report_members`).
- Matchmaker pairing: any two members of the same live session may CONNECT
  and get LPEER/LPEER6 endpoints plus a per-pair token, then punch directly
  or fall back to the relay. The host's session membership table is the
  authorization list. Per-pair relay is already sized for the largest
  rollback packet (1,200 bytes).
- `live_transport.c` already keeps a table of peers/routes with punch, relay
  fallback and direct upgrade, and demuxes the guest socket, server packets,
  Opus voice (`D2GD` kind 4) and the current rollback session.
- DOA TV and the lobby list already carry a lobby state
  (`TV_LOBBY_STATE`: flags, two fighter XUIDs, settings, player entries) and
  publisher failover between two fighters (`live_tv.c`,
  `tools/matchmaker_tv.py`).

### Rollback core (two-player today)

- `rollback.h`/`rollback.c`: `RecompRollbackSession` holds `local[]`,
  `remote[]` and `used[]` histories for two sides, window 8, history 64.
- `netplay.c`/`netplay.h`: `D2R2` UDP packets carry unacknowledged local
  pads (run-length encoded, 19 bytes per run, 34-byte header, max packet
  1,185 bytes), acks, sync samples, RTT and desync check hashes. One
  `RecompNetplay` holds one peer's state.
- `netplay_session.cpp`: `RollbackMode::Live` drives a fight from the
  frame boundary, with whole-RAM page snapshots/rewinds, save confirmation,
  desync span dumps, netplay stats, and two pads (`pads[2]`).
- `live_fight.c`: hooks `online_lockstep_frame` (`0x298930`),
  `battle_online_round_start` (`0xd1000`),
  `online_lockstep_request_stop` (`0x293980`),
  `online_seed_random_from_session` (`0x127a00`) and
  `fighter_should_crouch_after_move` (`0x11810`). It clears the known
  carry-over state, copies the session pads into `g_pad_state` slots 5/6,
  and shares seed inputs across peers.

### Port-drawn UI and tests

- `overlay_imgui_panel.cpp` draws the runtime overlay (chat, free camera);
  `live_tv_ui.c` draws the DOA TV browser/HUD; `overlay_hud_netplay.cpp` and
  `netplay_stats.c` draw the netplay readout.
- Relevant tests today: `recomp-runtime-rollback`, `-netplay`,
  `-live-transport`, `-live-client`, `-live-fight`, `-live-tv`,
  `-netplay-session`, `-game-state`, and `tools/test_matchmaker.py`.

## Architecture

Four layers, each testable without the game binary where possible:

1. **Team lobby layer** (`recomp-runtime/team_lobby.c/.h`, port-side UI):
   host-authoritative seats/teams/ready/picks/rotation over a port-only
   matchmaker-relayed channel, plus a port-drawn overlay on the game's lobby.
2. **Team match layer** (`recomp-runtime/team_match.c/.h`,
   `live_team_fight.c/.h`): turns a lobby's match configuration into a
   running 4P Tag fight in the guest: picks/stage, deterministic seed, four
   pad streams, hooks for match start/end and guest state cleanup.
3. **Four-player rollback** (generalized `rollback.c`, new
   `netplay_team.c/.h`, `RollbackMode::Team` in `netplay_session.cpp`):
   host-hub session, 4 input streams, rewind/prediction, desync checks.
4. **Transport and matchmaker extensions** (`live_transport.c`,
   `live_client.c`, `live_backend.h`, `tools/matchmaker.py`,
   `matchmaker_tv.py`): multi-peer rollback links for the hub, the new
   port-side lobby datagram kind, and TV/lobby roster format.

Offline 2v2 bypasses layers 1, 3 and 4: it only needs the M0 offline 4P Tag
bring-up and a small local seat/pick UI (four pads select their own
characters through the game's existing Tag select).

## 1. Team lobby

### Seats and state

```
Team A (side 0):  A1 (active 1st)   A2 (partner)
Team B (side 1):  B1 (active 1st)   B2 (partner)
Bench:            up to 4 more lobby members (spectate / next up)
```

Host-authoritative snapshot (kept in `team_lobby.c`, derived against the
host's `g_session_players`):

- roster: 8 slots with XUID, gamertag, virtual address, connected flag;
- format: `single` (existing behavior) or `tag2v2`;
- seats: `{xuid, team(0/1), slot(0/1), ready, pick{character,costume},
  cpu}` for the four active seats;
- bench order: XUIDs, with an optional "challenge next" marker;
- phase: `Forming -> Picking -> Ready -> Countdown -> Playing -> Result`;
- match: id, seed/token, stage id, side/character mapping, host as hub;
- epoch + sequence number and last-result/standings summary.

Everything except the host snapshot is derived; members never decide seats
or start a match.

### Lobby channel

Add a port-only `D2GD` kind 5 (team lobby control). It never reaches the
guest recvfrom queue. A small binary protocol, versioned and bounded:

- `HELLO` (member -> host): protocol version, XUID, last applied seq.
- `STATE` (host -> each member): full snapshot, `epoch`/`seq`, sent on every
  change and as a 1-2 s heartbeat. State is small (well under a relay
  packet); no deltas in v1.
- `ACK` (member -> host): applied `seq`; host retransmits to that member
  until acked (bounded backlog).
- `REQUEST` (member -> host): join seat / leave seat, toggle ready, pick
  character+costume, rematch vote, bench-up request.
- `LOADED` (member -> host) and `GO` (host -> members): match-start barrier
  (see section 2). `END` carries the deterministic result.

Host maps each transport peer (`virtual_ina`) to a XUID: the HELLO carries
the XUID, and the host accepts it only if it appears in
`g_session_players` / the matchmaker member list; pairing itself is already
token-authenticated by the matchmaker. The lobby channel uses the existing
transport peers and punch/relay routes. Sending to a member for the first
time asks the transport to introduce/pair with them through the existing
CONNECT flow (same-session rule).

The matchmaker must accept and relay `D2GD` kind 5 (`DATAGRAM_KINDS` /
`live_tv` validation in `tools/matchmaker.py`; update the client test
vectors in `tools/live_vectors.json` if the on-wire framing changes).
Older runners ignore the kind; older matchmakers drop it, so a 2v2 lobby
needs the redeployed matchmaker (same deployment note as DOA TV).

### Discovery and format advertising

- **DOA TV / lobby browser:** extend the lobby-state header with a versioned
  format/team extension (see section 4) so viewers and the browser can show
  `2v2 TAG`, team labels and four active fighters.
- **Quick Match / OptiMatch:** the game's create/search pages send session
  attributes from `g_session_attributes` (`0xf24918`); the mode attribute is
  always 3 and attributes 1/2 are the game's own match settings (0..5 and
  0/1). Repurposing one would change what the retail search UI shows, so do
  not do that. For v1, 2v2 lobbies are joinable through DOA TV's list,
  Friends/invites, or a port-side lobby browser/overlay; a dedicated
  matchmaker-visible format field in search results is a later, additive
  step if quick-match discovery is wanted.

### Host migration and roster changes

- The game's slot-0 successor becomes the new lobby host (existing retail
  path and `live_transport`'s leave forwarding). Keep the last snapshot on
  every member so the successor can adopt it.
- On host change the new host bumps `epoch`, reconciles seats against the
  current roster, clears ready bits and drops back to `Forming` (or aborts
  a running match; see section 3).
- Game-level joins/leaves (type 10 roster changes) are reconciled by the
  host: a leaver vacates a seat (bench shifts up if a challenge was queued);
  a bench member joining mid-match waits for the Result screen.
- Leaving the 2v2 format returns the lobby to `single` state with the
  overlay hidden.

### Lobby UI

Draw a port overlay (ImGui panel or HUD-text panel following the existing
patterns) over the game's lobby page:

- two team columns, bench row, gamertags, ready/connected indicators, pick
  portraits/names and stage;
- host cursor actions: move/kick seat, lock/unlock teams, toggle format,
  pick stage, start match / force ready; member actions: take/leave seat,
  ready, pick character/costume, rematch/bench-up;
- one-button help line matching the game's help bar style; input is ignored
  while any game menu/overlay (chat, DOA TV, pause) owns the pad, so the
  underlying lobby still navigates normally.

Character and costume picks live in the overlay (a compact 2x2 grid); the
game's online character select stays unused for 2v2 (section 2).

## 2. Match lifecycle and game-side setup

### Flow

1. **Forming:** host sets format `tag2v2` (available only while the lobby is
   not in a match). Members take open seats or the host assigns them.
2. **Picking:** once both teams have two seats, each seated player picks a
   character and costume; host picks the stage. Changing a pick clears that
   player's ready bit.
3. **Ready:** all four seats ready + host validates (`host in a seat` in
   v1) -> host presses Start. Host freezes the configuration, picks the
   match id, RNG seed/token and frame-0 seed, and sends `STATE` plus
   `MATCH_START`.
4. **Load barrier:** each of the four clients loads the 4P Tag match locally
   with the same seat/character/stage/seed mapping, then sends `LOADED`.
   When all four loaded, host sends `GO` with a short start delay; each
   client enters the fight at the agreed frame boundary (the same idea as
   the existing round-start/session-start handshake, extended to four).
5. **Playing:** four-pad rollback session (section 3). The fight runs the
   game's offline 4P Tag simulation; tag swaps and rounds are deterministic
   guest logic, not lockstep messages.
6. **Result:** round/match end is deterministic; each client reports its
   final result/ending state to the host with its last confirmed hash. Host
   broadcasts `END` and updates the lobby phase to Result (with a short
   timeout fallback if a client is silent). Rematch or rotation follows.

### Starting a 4P Tag fight from the lobby

The retail online flow is two-sided (online match scene, lockstep, two
pads). For 2v2 the plan is to load the **offline 4P Tag match path** directly
while the runner stays in online mode (clock locked, synchronous disc
reads), driven by the port:

- M0/Ghidra task: record the exact offline 4P Tag entry path: frontend mode
  9 / game modes `0xd`/`0xe`, the character-select side assignment
  (`g_player_pad_index`, `g_side_has_two_human_pads`, `g_game_tag_match`,
  `battle_*` functions), the match-load call that starts the fight, and which
  globals hold picks/costumes/stage/round rules. Write a port-side
  `team_match_start()` that sets those globals from the lobby match config
  and calls the game's own match-load sequence. **verify** whether the game's
  online-mode flags/session state need to be set for the offline tag path
  to behave (HUD names, pause menu, save suppression).
- Stage/character data: write picks into the same selection tables the
  offline Tag select writes. Reuse `stage_select.c`'s known stage list and
  `g_stage_ids`/`stage_slot` expectations; Miyama/variants follow the
  existing stage-select rules.
- **Determinism:** find the offline tag fight's RNG seeding call(s) and
  replace them with a shared seed from the match config (the online path's
  `online_seed_random_from_session` / `game_mode_match_update` reseed is the
  model). Every guest RNG that can affect the fight must advance from that
  seed; no time, `_rand()`, or per-side state.
- **Pads:** extend the session's pad mapping from two pads to four:
  `recomp_netplay_session_pad` exposes the four session pads on guest ports
  0..3, with the local player on the active guest port (`g_frontend_active_pad`
  or port 0) so the pause menu and rumble stay local. `g_player_pad_index`
  maps the game's four player slots to those ports per the match config.
  The offline fight's own `fight_copy_player_pads` then feeds all four
  input blocks each frame; hidden rollback reruns read the session's stored
  pads for that frame exactly as the two-player path does.
- **Carry-over state:** clear the same leftovers `live_fight.c` clears
  (`g_fighter_bone_matrices`, hurtbox slots, `g_side_has_two_human_pads`,
  `g_team_battle_rosters`, `g_round_end_banner_id`, ...) plus the 4P tag
  select/pick leftovers, before the session's first save.
- **Online-wait hooks:** audit the tag/round functions that block on online
  peer messages (`online_tag_swap_resync` 0xd1570,
  `online_team_swap_resync` 0xd2070, the round waits at `0xd1000`, `0xd1280`,
  `0xd1f10`, `0xd2070`) and confirm the offline tag mode does not wait on
  them; if any are called, hook them for the 4P path to the deterministic
  simulation or the host barrier. **verify**.
- **Saves:** reuse the `confirmSaveFrame` rule: no rewind may pass a save,
  and a save on a mispredicted frame ends the 4P match to the lobby (no
  retail lockstep fallback). Online mode already keeps saves to match
  boundaries; confirm the offline tag path under online mode does not write
  saves mid-fight. **verify**.
- **Result/stats:** the offline tag match may write CPU/offline records or
  nothing. For online 2v2 v1, record the result in lobby state only (no
  ranked stat writes); revisit later.

### Rotation

- **Rematch:** all four seated players ready again; same seats/sides, picks
  editable, host may swap sides.
- **Rotation:** from Result, host (or winner team) seats the first bench
  team against the winner; losers move to the bench end; ready bits clear.
  Both seated players of the incoming team pick before Ready.
- **Bench during a match:** bench players stay in the lobby and spectate via
  DOA TV/native spectator path (section 4); they never join the running
  session.

## 3. Four-player rollback netcode

### Rollback core generalization

Extend `rollback.c`/`rollback.h` to a fixed player count (2 keeps today's
behavior bit-for-bit; 4 is new):

- per-stream state: `local[4][HISTORY]`, `remote_count[4]`,
  `used[4][HISTORY]`; the local player index is `player`; `local_count` is
  the local stream's count.
- a frame is runnable when `frame < local_count` and, for every remote
  player, `frame < remote_count[r] + window`; the confirmed frontier is
  `min(local_count, min_r remote_count[r])`.
- a prediction mismatch on any remote stream sets
  `rewind_to = min(rewind_to, earliest mismatch frame)`; `used[r][f]` holds
  each remote pad a frame actually ran with.
- input delay: chosen from the worst host-link RTT/jitter, identical on all
  four clients (host computes and broadcasts it with `MATCH_START`/`GO` so
  every side uses the same delay and initial neutral frames).
- histories are 64 frames; the practical unacked depth is bounded by the
  rollback window plus input delay (see wire budget below).

Keep the existing two-player API as a thin wrapper so all current 1v1
tests and `netplay.c` stay unchanged.

### Host-hub session

New `netplay_team.c/.h` with its own wire magic (proposal: `D2R4` v1) and a
`TeamLink` per client/host pair:

- Roles: host is player index 0..3 (its own seat) and the hub; clients are
  the other three players. Each client has one link (to the host); the host
  has three links.
- Client -> host packet: sender player id, its local pads not yet acked by
  the host (run-length encoded), ack of the newest host bundle it has,
  sync/advantage sample, and newest confirmed fight hash.
- Host -> client packet: a bundle of the other three players' pads the
  client has not acked, ack of that client's pads, host confirmed frame,
  frame-delay/advantage state, hash checks, and session flags (pause/stop/
  dropped player). The host's own pad is one of the bundle streams for
  clients; the client's own pad comes from its local history.
- The host advances the canonical frame when all four streams are present
  (or its prediction window allows); clients run the same frame from the
  host's bundle and roll back when a late pad disagrees. Backpressure: if a
  client falls behind, the host holds broadcasts/new confirmed frames (the
  slowest link sets the pace), bounded by the existing session timeout.
- **Wire budget:** the largest relay payload is 1,200 bytes and the current
  packet cap is 1,185. A host-to-client bundle carries three remote pad
  streams. With the 19-byte run encoding, 16 unacked frames per stream cost
  16 * 19 * 3 + header = ~950 bytes, which fits. Cap each stream's carried
  history to `window + max_delay` (e.g. 16), do not reuse the 64-frame
  two-player ring on the wire, and add a unit test that encodes the worst
  case (all pads distinct, three streams) under 1,185 bytes. If the window
  ever needs to grow, add a compact pad encoding (the 18-byte pad is mostly
  zero; bit-pack analog buttons/sticks) before raising the cap.
- **Transport links:** extend `live_transport.c` from one bound rollback
  target to a small set of links keyed by `virtual_ina` (host: three,
  client: one). Reuse the existing peer table, punch/relay/direct-upgrade
  and per-pair relay framing. The current single-opponent API used by 1v1
  stays as-is. Host-to-client and client-to-host traffic all goes to the
  transport route for that peer, so direct P2P upgrades and relay fallback
  work per link without matchmaker changes. Relay throughput is per-pair
  metered, so the host's three links each stay in budget.
- **Seed/session inputs:** extend the shared seed inputs (match token, key,
  delay, input sequence) so all four clients start the fight with the same
  MT19937 state; log the inputs at session start as the two-player path
  does today.
- **Desync checks:** hash the fight-state spans exactly as `live_fight_rules`
  does (keeping per-player settings like widescreen/music out of the hash).
  Each client sends its newest confirmed-frame hash to the host; the host
  compares all four (including its own) and on mismatch broadcasts a fail
  notice with the frame and span request. Unlike 1v1 there is no fallback
  to two-sided lockstep: the host ends the session to the lobby and logs a
  D2DS dump if enabled. Clients also compare host-broadcast hashes so a
  lying/silent host is detected.
- **Stop/end:** the 4P match does not rely on `online_lockstep_request_stop`.
  Ending is driven by the deterministic match result plus host `END`; a
  client-initiated cancel/pause uses the same session flags as the existing
  pause rules (pausing stays local; only a genuine session stop is
  broadcast).
- **Disconnect handling:** if a client is silent past the timeout, the host
  marks that player dropped and replaces its pad stream with the neutral pad
  from the next confirmed frame, broadcast in the bundle; the other clients
  apply the same replacement at the same frame, so simulation stays in
  sync. If the host is silent, clients end the session and drop the match;
  the lobby's existing host migration (slot-0 successor) takes over the
  lobby and returns it to Forming. No mid-match hub migration in v1.

### Session driver

Add `RollbackMode::Team` in `netplay_session.cpp` (sharing the frame
boundary hook, save/rewind loop, desync log, stats and pad persistence with
`Live`), driven by `team_match.c` instead of `live_fight.c`'s two-player
round-start hook. The overlap to reuse should be factored cautiously:
snapshot/rewind, save confirmation, desync span hashing, hidden-frame draw
skips and rumble/tail handling are shared; the pad/session/transport pieces
are per-mode.

## 4. Transport, matchmaker and DOA TV changes

- **D2GD kind 5** (team lobby): validate/pass through relay in
  `tools/matchmaker.py` alongside kinds 1..4, keep the same per-pair caps and
  size limits, add vectors/tests.
- **TV lobby state v2:** extend `TV_LOBBY_STATE` with a versioned extension
  carrying format (`single`/`tag2v2`), team/side labels, and up to four
  active fighter XUIDs. Extend `TvSession`/`pick_publisher` failover to the
  four active fighters (host-preferred; bench members are not publishers),
  update `TV_STATE`/header encode/decode in `recomp-runtime/live_tv_wire.h`,
  `live_tv.c`, `live_client.c`, `live_backend.h` and `tools/matchmaker_tv.py`.
  Keep old clients and old servers working: decode the old two-fighter form
  when the extension is absent; old viewers ignore the extra bytes.
- **In-lobby bench spectating:** for v1, bench players watch through the
  DOA TV publisher path (host or active player publishes the native msg10
  stream, extended header lists four fighters). Native in-lobby spectator
  slot/subscribe behavior for 4P is a later polish item; the shadow-host
  synthesis already used by DOA TV is the fallback if the game's spectator
  code assumes exactly two fighters. **verify** with four local runners.
- **Roster/XUID mapping:** expose the authenticated peer-to-XUID mapping the
  lobby HELLO needs without changing guest-visible behavior (from the Live
  client/backend or verified against `g_session_players`).

## 5. Milestones

Each milestone lands separately, keeps existing tests green, and has an
explicit exit test. M0/M2 need Ghidra (`program_name="/DOA2.xbe"`); name any
newly confirmed functions/globals there and record them in the status
registry as the bring-up docs already do.

### M0 — Offline 4P Tag bring-up (small)

- Play offline Tag with four scripted pads / real controllers in the port:
  find the exact menu path (frontend mode 9 / game modes 0xd/0xe) and record
  the pad -> side -> character mapping, pick globals, stage globals, seed
  calls, tag-swap/round waits, and save writes in Ghidra. Fix any port-side
  blockers (input slot mapping, leftover clearing, hash/rules treating 4P tag
  state as per-side).
- Add a small deterministic test for the pad/side mapping helper and a
  bring-up note (in this file or `docs/bring-up.md`).
- Exit: a 4-pad offline 2v2 Tag match plays through rounds, tag swaps and a
  result; mapping and match-load entry documented; no online code touched.

### M1 — Lobby state, channel and overlay (no netcode change)

- Add `team_lobby.c/.h` state machine + tests: seats, teams, ready, picks,
  bench, phase transitions, host reconciliation, stale seq/epoch handling,
  host migration snapshot adoption.
- Add `D2GD` kind 5 codec and matchmaker relay validation + tests; wire it
  into `live_transport.c` as a port control queue (multi-peer send/receive
  through existing routes; no guest visibility).
- Add the port overlay (team columns, bench, ready, picks, host controls)
  over the game's lobby page; format toggle `single`/`tag2v2`; input gating
  against game menus and existing overlays.
- Exit: four runners in one lobby (local matchmaker) see seats/bench/ready/
  picks update live, survive a host migration, and an ordinary 1v1/Team
  Battle match still runs unchanged in `single` format.

### M2 — Lobby-driven 4P Tag match (single process, loopback pads)

- Implement `team_match_start()` using the M0 match-load path, match config
  (seats, characters, costumes, stage, sides), deterministic seed and
  leftover clearing; expose four session pads on guest ports 0..3 and map
  `g_player_pad_index` per the match config.
- Add `READY/LOADED/GO/END` barrier messages and the Result/rotation state
  transitions (without network rollback yet; drive pads locally with four
  scripted sequences or the existing loopback harness).
- Exit: a scripted 4-pad match starts from a lobby-style config, runs
  deterministically over loopback/SyncTest (identical guest RAM on replay),
  reaches Result, returns to the lobby, and a rematch restarts cleanly.

### M3 — Four-player host-hub rollback

- Generalize `rollback.c` to N streams with tests (mispredictions on any
  stream, per-stream windows, earliest-rewind rule, 2-player behavior
  unchanged).
- Add `netplay_team.c/.h` (D2R4 encode/decode, size-budget tests, acks/
  bundles/loss/reorder, malformed input rejection) and the host-hub logic
  (three client simulators in-process over UDP sockets for tests, variable
  per-link lag/jitter/loss; neutral-pad drop substitution; host-silence
  abort; desync mismatch detection).
- Extend `live_transport.c` with multi-peer rollback links (host 3, client
  1) reusing punch/relay/upgrade; tests cover direct, relay, and mid-session
  upgrade on each link.
- Add `RollbackMode::Team` to `netplay_session.cpp`, four pads in the
  session, shared delay/seed broadcast, save-confirmation and desync-dump
  paths; hook 4P match start/end in `live_team_fight.c`.
- Exit: four runners against a local matchmaker on one machine complete
  repeated 2v2 matches with simulated latency/loss, rollbacks observed in
  netplay stats, no desync; bench spectating at least via the host stream;
  client silence substitutes neutral pads and continues; host silence
  returns everyone to the lobby. Existing `recomp-runtime-*` suite and
  `tools/test_matchmaker.py` stay green.

### M4 — Rotation, TV/discovery polish, docs

- Rematch/rotation/bench-up flow end to end, team side swap, host seat
  management, Result screen summary; DOA TV/lobby-state v2 (format/teams/
  4 fighters, publisher failover across four), browser badge, spectator
  roster.
- Discovery path (DOA TV browser / invites / port-side browser), host
  migration between matches, disconnect UX messages.
- Update `docs/features.md`, `docs/xbox-live.md`, `docs/rollback-netcode.md`,
  `docs/matchmaking.md` and `docs/bring-up.md`; keep `public-export.json` in
  sync.
- Exit: full four-runner 8-slot lobby run (4 active + bench rotation +
  spectating), docs updated, public checks pass.

### Later (not in v1)

- Two local pads on one client (couch teammate online).
- CPU seat online after a drop (requires synced CPU RNG/AI inputs).
- Mid-match host migration / hub failover.
- Dedicated Quick Match/OptiMatch 2v2 matchmaking and ranking semantics.
- Mixed offline/online split: two local players on one PC against two remote
  players.

## 6. Testing and checks

Follow `docs/development.md` for the public checks before any merge:
`python -m unittest discover -s tools -p "test_*.py"`,
`python tools/public_export.py verify --require-public-tree`, CMake build
and `ctest` for `recomp-runtime`.

New tests to add as the milestones land:

- `team_lobby_test.c`: state machine, seat/ready rules, stale seq/ack,
  roster reconciliation, host migration, protocol validation.
- Extend `recomp-runtime-rollback` and `recomp-runtime-netplay` tests for
  four streams and the new wire codec; `netplay_team_test.c` for the hub
  simulation, size budget, loss/reorder, neutral-pad substitution, hash
  mismatch.
- `live_team_fight_test.c` / extend `live_fight_test.c` and
  `netplay_session_test.cpp` for 4-pad guest state, active-port local pad,
  4P seed inputs, leftover clearing, save waits.
- Extend `recomp-runtime-live-transport` / `-live-client` / `-live-tv` for
  multi-peer rollback links, D2GD kind 5, and TV lobby-state v2.
- `tools/test_matchmaker.py` for kind 5 validation/relay and TV state v2;
  keep the byte vectors in `tools/live_vectors.json` covering old and new
  forms.
- Manual/scripted four-runner run with local matchmaker
  (`python tools/matchmaker.py --address 127.0.0.1 --port 47790 --store ...`,
  four `RECOMP_LIVE_IDENTITY` files and play folders): lobby, seats, picks,
  ready, match, result, rematch, bench rotation, spectating, drop tests.
  Real two-machine/cross-internet verification later, as with the existing
  Live feature.

## 7. Risks and open questions

- **Offline 4P Tag correctness in the port is the first unknown.** The game
  code is there, but the port has only played Tag lightly. M0 must prove the
  match runs, maps pads correctly and exits cleanly before online work
  builds on it. If the offline path turns out to be broken or missing a
  clean entry point, M2 falls back to driving the game's Tag select flow or
  extending the online match scene, which is more invasive.
- **Online-mode interactions.** The 2v2 fight runs the offline tag path
  while logged on: online flags in the fight (HUD, pause, save suppression,
  round-end/tag-swap waits) may assume two-sided lockstep. Each one found in
  M0/M2 needs a documented hook.
- **Wire budget and worst-link latency.** Three remote streams under the
  1,185-byte relay packet cap allow roughly a 16-frame unacked window; with
  input delay up to 8 and 4 peers, spikes beyond that stall the host and
  grow rollback depth. Measure with netplay stats; compact pad encoding is
  the escape hatch.
- **Host disconnect ends a match in v1.** Acceptable for first delivery but
  a known downgrade versus 1v1's game lockstep fallback. Document in the
  feature notes.
- **Matchmaker deployment.** D2GD kind 5 and TV state v2 require the
  matchmaker to be redeployed; older servers drop the lobby channel, so a
  2v2 lobby needs a compatible server (the DOA TV deployment note already
  establishes this pattern).
- **CPU AI determinism.** The guest CPU calls CRT `_rand()` per thread, not
  the synced MT19937, so online CPU seats are excluded until a deterministic
  pad/AI source is designed. Offline CPU seats use the game's own AI as-is.
- **Stats/rankings.** Decide later whether 2v2 results write anything to
  rankings; v1 only stores them in lobby state.
- **Lobby format discovery.** Reusing the game's session attributes could
  confuse retail search filters; v1 advertises through DOA TV/overlay/
  invites instead, with a matchmaker field added later if needed.

## 8. File map (proposed)

New:

- `recomp-runtime/team_lobby.c/.h`, `team_lobby_test.c`
- `recomp-runtime/team_match.c/.h`, `live_team_fight.c/.h`
- `recomp-runtime/netplay_team.c/.h`, `netplay_team_test.c`
- `recomp-runtime/team_lobby_ui.c` (or an ImGui overlay panel function)

Modified:

- `recomp-runtime/rollback.c/.h` (N-stream rollback)
- `recomp-runtime/netplay_session.cpp/.h` (`RollbackMode::Team`, 4 pads,
  team hooks)
- `recomp-runtime/live_fight.c` (shared leftovers/hash helpers if lifted
  out; keep the 1v1 hooks intact)
- `recomp-runtime/live_transport.c/.h` (multi-peer rollback links, D2GD
  kind 5 queue)
- `recomp-runtime/live_xapi.c`, `live_client.c`, `live_backend.h`
  (XUID/peer mapping, TV state v2)
- `recomp-runtime/live_tv.c`, `live_tv_wire.h`, `live_tv_ui.c`
  (format/team/4-fighter roster and publisher failover)
- `recomp-runtime/overlay_imgui_panel.cpp` or `live_tv_ui.c` (lobby
  overlay), `CMakeLists.txt`
- `tools/matchmaker.py`, `tools/matchmaker_tv.py`, `tools/test_matchmaker.py`,
  `tools/live_vectors.json`
- docs and `public-export.json` when each part lands
