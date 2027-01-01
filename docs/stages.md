# Stages: architecture, custom stage creator, and DOA3 porting

This document captures how Dead or Alive 2 Ultimate constructs, loads, collides,
renders, and transitions stages, followed by a design for a data-driven Stage
Creator mod and a technical feasibility analysis for porting stages from Dead or
Alive 3.

All addresses and struct layouts below come from static analysis of `/DOA2.xbe`
and `/DOA3-default.xbe` in Ghidra, cross-referenced with the native runtime in
`recomp-runtime/`.

---

## 1. How DOA2U stages are constructed

DOA2U's stage engine is **code-driven, not data-driven**. Geometry, textures,
heightmaps, and wall segments live in external files, but almost every stage's
scene graph, lighting, collision bounds, multi-tier transitions, hazards, and
special effects are wired directly into `/DOA2.xbe` by stage ID.

### 1.1 Stage IDs and global tables

The engine indexes stages with a `uint8_t` stage ID across a 71-entry table
(`0..70`, bounded by `< 0x47` in `FUN_00149f50` / `FUN_00149f90`; `0xff` is
reserved for Random). Each stage ID fans out across several parallel static
tables:

| Table | Address | Stride / Layout | Purpose |
| --- | --- | --- | --- |
| `g_stage_xpr_file_ids` | `0x00693c30` | 4 B (`int16_t xpr`, `int16_t bin`) | Archive file IDs for the stage resource package and binary data block (`-1` = none) |
| Stage SFX bank map | `0x00693d90` | 2 B (`uint16_t`) | Stage ambient/environmental sound bank ID (`0xffff` = none), read by `FUN_000d46f0` |
| Partner stage map | `0x00695978` | 1 B (`int8_t`) | Linked lower-tier stage ID for dual-slot multi-tier stages (`-1` = single-slot, `-2` = lower-tier partner) |
| Stage Select entries | `0x006e22b0` | 24 B | Random flag, 3 variant stage IDs (`+1..+3`), name label (`+4`), 4:3 and 16:9 thumbnail IDs (`+8`, `+0xc`) |
| Stage groups | `0x00693370` | 5 B (`ptr`, `u8 count`) | Groups stage variants sharing a Stage Select / Time Attack pool |
| Shadow / ambient params | `0x006e29e8` | 20 B | Shadow light position (`shadow_light_set` `0x00062220`) and shadow intensity (`+0x10`), read by `stage_shadow_apply` (`0x0014c430`) |
| `g_stage_light_table` | `0x006c9bf8` | 320 B (4 lights × 20 dwords) | Per-stage lights, read by `stage_light_table_load` (`0x00118570`); see section 1.4 |
| `g_stage_fog_table` | `0x006c9318` | 32 B (8 dwords) | Per-stage fog, read every frame by `stage_fog_update` (`0x00118c90`) |
| `g_stage_descriptors` | `0x006e2f78` | 4 B (`StageDesc*`) | Pointer to `{init, update, callback2}` function trio per stage ID |
| Audio / reverb params | `0x006e3128` | 8 B (`u32`, `u32`) | Per-stage acoustic/reverb preset IDs passed to `FUN_0014a0f0` |
| Interactive event hooks | `0x006e3360` | 4 B (`ptr`) | Per-stage callback table for wall/prop breakables (`FUN_0014a260` calls `entry + 0xc`) |
| Area shift table | `0x006a7e98` | 12 B (`s8 stage`, `s8 mode`, `u16 pad`, `ShiftRec*`, `u32`) | Null-terminated (`-1`) list of 29 entries governing multi-tier coordinate shifts and slot swaps |

**Unused placeholder slots:** Eight stage IDs inside the 71-entry table (`4`,
`6`, `22`, `66`, `67`, `68`, `69`, `70`) have `xpr = -1`, `bin = -1`,
`sfx = 0xffff`, and point at `stage_shared_update_25ee10` (`0x0025ee10`), which
draws a cyan (`0xff0099ff`) debug wireframe floor grid.

### 1.2 Dual-slot RAM pools and streaming

DOA2U does not dynamically allocate stage memory per fight. At boot,
`FUN_000d8500` (`0x000d8500`) carves **two fixed 6.75 MB stage slots** (`slot 0`
and `slot 1`) out of a contiguous pool (`DAT_00e659b0`), addressed via a
20-byte-per-slot descriptor array (`DAT_0087d08c` / `DAT_0087d090` /
`DAT_0087d094` for slot 0; `DAT_0087d0a0` / `DAT_0087d0a4` / `DAT_0087d0a8` for
slot 1):

| Buffer | Slot 0 offset | Slot 1 offset | Size | Contents |
| --- | --- | --- | --- | --- |
| Resource package (`.xpr`) | `+0x00438000` | `+0x00af8000` | 6 MB (`0x600000`) | Xbox XPR0 textures, vertex/index buffers, model tables |
| Binary data (`_dat.bin`) | `+0x00a38000` | `+0x010f8000` | 512 KB (`0x80000`) | Heightmap/zone grid, wall segments, stage-specific data |
| Work / scratch buffer | `+0x00ab8000` | `+0x01178000` | 256 KB (`0x40000`) | Per-stage runtime dynamic buffers and state |

The active slot index lives in `g_stage_slot` (`0x008783a9`, value `0` or `1`),
and the stage ID currently loaded in each slot lives in `g_stage_ids[2]`
(`0x0087cfa4`).

Loading a slot runs as a 3-stage async state machine in `stage_slot_load_step`
(`0x000d42c0`), triggered by `FUN_000d56b0`:

1. **State 0 (evict & request):** If the slot holds a previous stage, calls
   `FUN_00149f90` (`callback2(slot, 2)`) to delete that stage's vertex shaders
   and GPU resources. Queues async `file_load_request` reads for the new stage's
   XPR and BIN file IDs directly over the slot's fixed buffers.
2. **State 1 (poll I/O):** Polls `FUN_000d7230` / `FUN_000d6d80` until both
   reads finish.
3. **State 2 (fixup & notify):** Updates `g_stage_ids[slot]`, parses the XPR
   bank into `&g_stage_xpr_banks[slot]` via `xpr_bank_load` (`0x0028a080`), and
   calls `FUN_00149f50` (`callback2(slot, 1)`) so the stage can parse its
   `_dat.bin` and create shaders.

### 1.3 Stage asset binary formats

Every playable stage pairs two entries from the disc AFS archives:

#### A. Stage resource package (XPR0)

Parsed by `xpr_bank_load` (`0x0028a080`) in three passes:

1. **Optional decryption (`xpr_bank_decrypt`, `0x00289e40`):** Checks the first
   dword against the standard Xbox XPR0 magic (`0x30525058`, `"XPR0"`). **If
   the file already starts with `"XPR0"`, decryption is skipped.** Otherwise it
   derives `key = first_dword ^ 0x30525058` and decrypts `[+0x0c .. total_size]`
   with `FUN_00289da0`. Custom `.xpr` files therefore do not need re-encryption.
2. **Resource registration (`xpr_bank_register_resources`, `0x00289f80`):**
   Walks the XPR0 header table starting at `+0x0c` (with bulk data base at
   `base + *(u32*)(base + 8)`):
   - Type `0x80000000` (user-data model table): stored at `bank+0x24` (pointer)
     and `bank+0x28` (byte length).
   - Type `0x80000001` (secondary metadata chunk): stored at `bank+0x2c`/`+0x30`.
   - `(common & 0x70000) == 0`: vertex/index buffers, registered via
     `D3DResource_Register` (types 3/4/5 advance 20 bytes; types 6/7/9 advance
     12 bytes).
   - `(common & 0x70000) == 0x40000`: textures, registered via
     `D3DResource_Register`.
3. **Model pointer fixup (`xpr_bank_fixup_models`, `0x00289e90` →
   `model_fixup_buffers_and_textures`, `0x00289c80`):**
   Reads `model_count = *(u32*)(chunk + 4)` and the array of relative offsets at
   `chunk + 0x14`, populating `g_stage_model_table` (up to 640 models per slot).

Each model consumed by `model_draw` (`0x00288aa0`) sits inside the XPR0 header's
`0x80000000` chunk (`{type, length, bytes...}`), where model offsets and
index-buffer offsets are relative to the file start while vertex-buffer and
texture data offsets are relative to the bulk data base (`base + header_size`):

- **Header (`0x20` bytes):** skinning variant at `+0x04` (`0` = static),
  buffer-pair count `N` at `+0x08`, and bounding sphere (`x, y, z, r`) at
  `+0x10` for `view_cone_cull_sphere`.
- **Stream table (`+0x20`, `2 * N` entries of 16 bytes each):**
  `{int32 vb_count, D3DVertexBuffer* vb, int32 ib_count, D3DIndexBuffer* ib}`.
  `model_fixup_buffers_and_textures` binds each VB from the registered XPR
  buffer table and synthesizes an Xbox `D3DIndexBuffer` header via
  `XGSetIndexBufferHeader` pointing at `file_base + offset`. The stream index
  selected by the draw descriptor also determines the vertex format (stream 0
  is 32-byte position/normal/UV).
- **Sub-mesh draw block stream (`+0x20 + N * 0x20`, zero-terminated):**
  - `+0x00`: `uint32_t flags` — bits `0..2` select the render path (`1`, `3`,
    `4` → `FUN_002871c0`; `5` → `FUN_00287440`; default → standard material +
    `mesh_draw_indexed_strip`); bit `30` (`0x40000000`) disables per-block
    frustum culling.
  - `+0x04`: `uint32_t byte_size` (used when skipping a culled block; on the
    default draw path `model_draw` advances by `0x70 + tex_count * 16 + 16`, so
    both must match).
    In `model_draw` types `1`, `3` and `4` queue the block for the end of the
    frame, blended: `1` in draw order, `3` sorted back to front, `4` last. The
    sort uses the model's sphere, or the block's own with bit `8` (`0x100`).
  - `+0x0c`: render states (`apply_block_material` `0x00286c00`): bits `0..1`
    cull (`0` draws both sides, `1` culls), bit `2` turns fog off, bit `3`
    leaves the depth buffer unwritten.
  - `+0x10`: per-block bounding sphere; `+0x20..+0x63`: material parameters
    (`apply_block_material`).
  - `+0x64`: `int32_t tex_count`.
  - `+0x70`: `tex_count` texture-stage entries (16 bytes each); dword 0 starts
    as a texture index and is fixed up to a `D3DTexture*` (`< 0` or `0x888`
    becomes `NULL`).
  - Immediately after texture stages: 16-byte indexed-strip draw descriptor
    passed to `mesh_draw_indexed_strip`.

#### B. Stage binary data block (`_dat.bin`)

The `_dat.bin` buffer starts with a table of relative `int32_t` offsets to
sub-area collision blocks and stage-specific auxiliary chunks (cameras, prop
curves, particle/actor tables). Each sub-area collision block (`_DAT_00e0d658`,
bound by `stage_ground_bind_slot_data` `0x001403f0` and per-stage functions
under `FUN_00143b10`) has a 3-dword header:

```c
struct StageCollisionSubArea {
    int32_t heightmap_offset; // relative to this struct -> uint16_t[grid_w * grid_h]
    int32_t vertices_offset;  // relative to this struct -> float[3] (12 B each in DOA2U)
    int32_t segments_offset;  // relative to this struct -> StageWallSegment[wall_count]
    int32_t segments_end;     // relative to this struct -> end of segment array
};
```

1. **Heightmap and floor-zone grid (`g_stage_ground` at `0x00e0d690`):**
   - `g_stage_ground` is a 10-dword struct populated by per-stage/per-area C code
     in `FUN_00143b10`:
     `[0]` cell size (`float`), `[1]` height divisor (`float`), `[2]` base Y
     (`float`), `[3]` min X, `[4]` min Z, `[5]` max X, `[6]` max Z, `[7]` grid
     width (`int`), `[8]` grid height (`int`), `[9]` data pointer. Grid points
     are indexed as `ix * grid_h + iz`, with `max_x = min_x + (grid_w - 1) * cell_size`
     and `max_z = min_z + (grid_h - 1) * cell_size`.
   - Each cell is a `uint16_t`:
     - **Low 12 bits (`cell & 0x0fff`):** quantized height, bilinearly
       interpolated in `stage_floor_height_at` (`0x00146e90`) as
       `interp(h) / grid[1] + grid[2] + 1.0f` (note the fixed `+1.0f` lift,
       matching the `+1.0` Y translation in stage draw routines; tools that
       quantize against world `base_y` must account for this offset).
     - **High 4 bits (`cell >> 12`, read by `floor_zone_at` `0x001448c0`):**
       surface/zone tag (`0x0..0xd` walkable surface/material/trigger, e.g.
       `0x7` triggers floor-hazard impact checks in `fighter_hit_frame_process`
       `0x00107170`; `0xe` marks a pit/drop-off hole where
       `stage_floor_height_at` returns a low fallback Y; `0xf` is returned
       whenever `(x, z)` lies outside `[min_x..max_x] x [min_z..max_z]`).
       Zone `0xf` inside the grid marks cells where the camera tests walls:
       `stage_zone_wall_at` (`0x00146a60`) runs `stage_object_pick` mode 0
       only there (or off the grid), and the camera code pushes the camera's
       look-at point back along the wall normal when it returns a wall type
       `> 0xe`. The camera eye is held in by a ray from the look-at point
       (`stage_camera_wall_ray` `0x00148150` → `stage_wall_ray_cast`
       `0x00147b30`), which skips the types `camera_wall_type_passes`
       (`0x00033bc0`) lists; see `camera_constrain_to_stage` (`0x00039390`)
       and `camera_mode8_update` (`0x00046b90`). The eye's minimum height is
       per stage ID (`stage_camera_floor_at` `0x000321d0`; unknown IDs get
       −10000, so only the floor-plus-margin limit applies).
2. **Wall and boundary segments (`stage_object_distance` `0x00144a90`,
   `stage_object_pick` `0x00145750`):**
   - Vertex array: packed `{float x, float y, float z}` (12 bytes per vertex).
   - Segment array: 8 bytes per segment:
     ```c
     struct StageWallSegment {
         uint16_t v0;          // index into vertex array
         uint16_t v1;          // index into vertex array
         uint16_t normal_yaw;  // 16-bit angle (0..65535 -> 0..2pi); (sin, cos) points out of the arena
         uint8_t  wall_type;   // 0..14 skipped by fighter collision; 15..253 colliding walls; 0xfe special
         uint8_t  flags;
     };
     ```
   - `stage_object_pick` filters by query mode: fighter collision and outer
     boundary modes (`0`, `1`, `3`) test `wall_type >= 0x0f && wall_type != 0xfe`
     (skipping `0..14` and `0xfe`); camera collision mode (`2`) skips types
     listed in `FUN_00033bc0` (`< 0x0f` plus `0x10`, `0x12`, `0x14`, `0x16`,
     `0x17`, `0x1a`, `0x1c`, `0x1f`, `0x21` and `0x22`). An arena wall of any
     other type, such as `0x13`, also holds the camera inside the arena.
   - Note that `grid_w`, `grid_h`, world bounds, scale, and `wall_count`
     (`DAT_00e0d65c`) are **not stored in `_dat.bin`** — they are hardcoded in
     the per-stage functions under `FUN_00143b10`.

### 1.4 Stage task lifecycle and rendering

`stage_task` (`0x0014c610`) runs once per frame inside the game's cooperative
fiber scheduler:

1. Detects slot/stage changes (`DAT_006e3108 != g_stage_slot` or
   `DAT_006e3109 != g_stage_ids[g_stage_slot]` or `DAT_0087ad3a != 0`) and
   invokes `FUN_0014c4a0` (`0x0014c4a0`), which:
   - Calls the outgoing stage's `callback2(old_slot, 4)` (deactivate scene).
   - Resets scene texture registrations (`FUN_00281e40`/`FUN_00281e50`) and
     calls the incoming stage's `callback2(new_slot, 3)` (activate scene).
   - Rebinds collision (`FUN_00144f70` → `FUN_00144660` → `FUN_00143b10`),
     resets wind (`wind_reset_for_stage` `0x0026b300`), applies per-stage
     shadow/ambient settings (`FUN_0014c430`), configures stage reverb
     (`FUN_0014a0f0`), and calls `desc->init(stage_ctx)`.
2. Every active frame, updates wind and calls `desc->update(stage_ctx)`.

The 4 message codes passed to `desc->callback2(slot, msg)` are:

| `msg` | Caller | Responsibility |
| --- | --- | --- |
| `1` | `FUN_00149f50` | Post-load: parse `_dat.bin` extras, allocate work-buffer state, create stage vertex shaders |
| `2` | `FUN_00149f90` | Pre-unload: delete vertex shaders and release slot GPU state before overwriting the slot |
| `3` | `FUN_0014c4a0` | Activate: bind active scene textures/targets when this stage becomes live |
| `4` | `FUN_0014c4a0` | Deactivate: tear down active scene hooks when switching away from this stage |

Drawing complexity varies wildly by stage: minimal stages like `stage14_update`
(`0x00167200`) simply push a matrix, translate `+1.0` in Y, and call
`model_draw()`, while full fighting stages draw dozens of indexed models from
`g_stage_model_table`, run custom particle/ribbon/actor updates, configure floor
mirror render targets (`floor_mirror_*`, `0x00279b60..0x0027aa70`), render
stage shadow maps (`stage_shadow_map_render`, `0x00278720`), apply fog
(`stage_fog_apply`, `0x00286000`), and drive custom bump/water/program8 shaders.

#### Stage lights and fog

Lights and fog are data, read by stage ID from two tables:

- **Lights.** `stage_lights_update` (`0x00118a00`, from `stage_task`) calls
  `stage_light_table_load` (`0x00118570`, cdecl `(descriptors, stage id)`),
  which copies the stage's 4 rows of `g_stage_light_table` (`0x006c9bf8`,
  `0x140` bytes per stage) into `g_stage_light_descs` (`0x00df44a0`, four
  22-dword descriptors). A row is `type` (`0` off, `1` directional, `2` point,
  `3` spot, through `0x007aff38`), ambient RGB, diffuse RGB, `u16` pitch and
  yaw, position, attenuation 0..2, range, falloff, theta, phi and a specular
  scale (specular = diffuse × scale). Every frame `render_frame_begin_task` →
  `0x00119290` → `stage_lights_commit` (`0x00116bc0`) runs `ambient_set`
  (`0x00285d00`) on light 0's ambient (the stage's ambient), `light_set`
  (`0x00285be0`) on each light into `g_lights` (`0x00ea62e0`, `D3DLIGHT8` +
  enable, `0x70` bytes each), then `lights_commit` (`0x00285ec0`:
  `SetLight`/`LightEnable` for 4 lights, `D3DRS_AMBIENT`). `light_set` makes a
  direction from the angles (`angles_to_direction` `0x00283980` of `-pitch`,
  `yaw`; 65536 = one turn), `-(sin yaw cos pitch, sin pitch, cos yaw cos
  pitch)`, and `lights_commit` zeroes each light's own ambient, so only light
  0's is ever seen.
- **Fog.** `stage_fog_update` (`0x00118c90`, every frame from `0x00119290`)
  copies the stage's row of `g_stage_fog_table` (`0x006c9318`, 8 dwords) into
  `g_fog` (`0x00ea64a0`) with `fog_set` (`0x00285dc0`) and applies it with
  `fog_commit` (`0x00286160` → `stage_fog_apply`): mode (`D3DFOG_LINEAR` = 3;
  0 turns fog off), alpha (`255.0`), color as floats 0..255, start, end,
  density. Scene `6` with `0x008a56b0` set, or the demo flag `0x00df493c`,
  pick another fog.

The unused IDs do not have empty rows: ID 66's lights are a bright warm
directional set (light 0 diffuse `1.6, 1.6, 1.5`, ambient `0.29, 0.28, 0.25`)
and its fog is grey (`176, 176, 177`, `33`..`1281`), so a custom stage without
`lighting` inherits them.

### 1.5 Multi-tier transitions and RAM behavior

DOA2U uses **two distinct multi-tier strategies**, controlled by `DAT_006a7e98`
(read by `stage_area_shift_lookup` `0x00100e50`) and the partner table
`DAT_00695978`:

1. **Single-slot multi-area (`mode == 2` in `DAT_006a7e98`):**
   All tiers live inside one 6 MB `.xpr` and one 512 KB `_dat.bin` (e.g., stages
   10/11, 18/63/64/65, 19, 31, 50, 52, 53, 57). Falling updates the area index
   `DAT_0087d570`, `FUN_00144660` maps it to collision sub-area `DAT_00877c20`,
   and `FUN_00143b10` rebinds `g_stage_ground` to a different sub-area offset in
   the same `_dat.bin`. Nothing is evicted or loaded.
2. **Dual-slot paired stages (`mode == 0` upper / `mode == 1` lower, partner in
   `DAT_00695978`):**
   Upper and lower tiers are separate stage IDs (pairs `0↔3`, `1↔26`, `8↔33`,
   `12↔13`, `15↔16`, `21↔30`, `34↔35`, `61↔62`) occupying slot 0 and slot 1.
   - At match/round start (`FUN_000c8fb0`, `FUN_000c92c0`), the game queues the
     partner stage into the inactive slot (`g_stage_slot ^ 1`) asynchronously,
     evicting whatever was previously in that inactive slot (`callback2(slot, 2)`).
     (For single-slot stages, `FUN_000c92c0` instead uses the inactive slot to
     preload the next opponent's stage in Arcade/Story/Time Attack.)
   - Each area has a 20-byte shift record:
     ```c
     struct StageAreaShift {
         float    dx, dy, dz;   // coordinate delta between upper and lower origins
         uint16_t yaw;          // 16-bit rotation delta
         int8_t   swap_slot;    // +14: 1 -> flip g_stage_slot ^= 1
         int8_t   mode_override;// +15: used when swap_slot == 0
         int8_t   skip_xform;   // +16: 1 -> skip fighter coordinate transform
         int8_t   pad[3];
     };
     ```
   - During a fall (`stage_fall_state_update` `0x00108200` →
     `stage_area_shift_fighters` `0x00102dc0`), if `swap_slot == 1`, the engine
     calls `FUN_000c91e0()`. If the partner stage already finished background
     streaming into `g_stage_slot ^ 1`, the swap happens on that frame; if it is
     still loading, `FUN_000c91e0` suspends the fight tasks and yields until the
     async load completes. It then flips `g_stage_slot ^= 1`, transforms both
     fighters' positions, headings, floor heights, and position histories by
     `(dx, dy, dz, yaw)`, and `stage_task` immediately deactivates the old
     stage's active scene (`callback2(old, 4)`) and activates the new slot
     (`callback2(new, 3)` → `init`). The old stage's raw slot buffer stays in
     the inactive slot until the next stage load overwrites it.

### 1.6 Audit of stage-ID dependencies in `/DOA2.xbe`

Across `/DOA2.xbe`, `g_stage_ids` (`0x0087cfa4`) is referenced in **191 unique
functions** (294 references) and `g_stage_slot` (`0x008783a9`) in **740 unique
functions** (1,109 references). Grouping the 191 `g_stage_ids` functions by code
region shows every subsystem that branches on stage ID:

| Code range | Functions | Subsystems |
| --- | --- | --- |
| `0x00010000..0x0003ffff` | 17 | Camera scripts (`camera_stair_fall_script` `0x32a90`, stage camera bounds/offsets) |
| `0x00040000..0x0006ffff` | 18 | Fighter ground clamping, cloth/accessory/costume stage overrides, shadow/light setup |
| `0x000a0000..0x000dffff` | 33 | Mode/Story/Time Attack stage selection, pair preloading (`FUN_000c8fb0`, `FUN_000c92c0`), `stage_slot_load_step`, round start |
| `0x000e0000..0x000fffff` | 10 | Fighter floor height queries, stage SFX bank routing (`game_sfx_id_category` `0xfbaf0`, `FUN_000fbcc0`) |
| `0x00100000..0x0011ffff` | 36 | Multi-tier transitions (`stage_area_shift_lookup`, `stage_area_allows_fall`), `stage_boundary_constraint_update`, `stage_fall_state_update`, `ring_out_edge_check`, ledge falls, hit/hazard reactions |
| `0x00120000..0x0013ffff` | 9 | Stage Select preview (`stage_preview_load`), online match stage sync |
| `0x00140000..0x0014ffff` | 43 | Ground/collision binding (`FUN_00143b10`, `FUN_00144660`, `FUN_00144f70`), `stage_floor_height_at`, `stage_task`, `FUN_0014c4a0`, `FUN_0014a260`, occlusion/mesh queries |
| `0x001d0000..0x001effff` | 10 | Stage-specific helpers (Miyama variants, dynamic props) |
| `0x00260000..0x002affff` | 15 | Wind (`wind_reset_for_stage`), stage lighting/shaders/effects, online match role & stage broadcast |

**Key takeaway:** Almost all of the 191 branches are `switch(stage_id)` blocks
with safe `default:` fallbacks for special-case stages (ramps, stairs, snow
storms, breakables, elephants, multi-tier falls). A new single-tier stage that
does not opt into those special cases only needs hooks at the core dispatch
boundaries listed in Section 2.

---

## 2. Stage Creator Mod architecture

Because this port compiles the game to native C and routes guest functions
through `recomp_lookup_manual()`, a **Stage Creator mod** does not need binary
patching of `DOA2.xbe`. Instead, `recomp-runtime/` can expose a **generic,
data-driven stage runner** that loads user-authored stage bundles from `mods/`.

### 2.1 On-disk custom stage bundle format

Each custom stage lives in a self-contained folder under `mods/<mod>/stages/<slug>/`:

```text
mods/<mod>/stages/<slug>/
  stage.json            # manifest: metadata, lighting, fog, spawns, areas, transitions
  stage.xpr             # unencrypted XPR0: up to 6 MB of header, 48 MB of vertices and textures
  collision.bin         # compiled heightmap/zone grids + wall vertices + wall segments
  thumb_4x3.png         # Stage Select 4:3 preview (or fallback ID)
  thumb_16x9.png        # Stage Select 16:9 preview (or fallback ID)
  sounds.json, *.wav    # optional: the stage's own sounds
```

`sounds.json` names what `custom_stage_sounds.c` plays: `events` (a name for each) and `ambience` (a list), each a
sound of `files` (one of them plays, 16-bit 48 kHz WAV), `volume`, `pitch` (semitones either way), `near`, `range` and
`far_volume` (metres from the camera), and for ambience `pos` and `every` (seconds between two plays; none: a loop).
It follows the S.E. Volume option, stays out of guest RAM and out of the digest that online players compare, and a
frame that rollback runs again does not play its events again. A vehicle's sounds move with it, and its loops end when it
is gone.

Suggested `stage.json` schema (tiered by milestone):

- **Metadata:** `name`, `author`, `version`, `tags`, `tag_mode_allowed`,
  `bgm_track` (optional Jukebox/BGM ID), `reverb_preset`, `sfx_bank_stage_id`
  (borrow footsteps/ambient SFX from an existing stage ID), `thumbnail_stage_id`
  (the retail stage whose Stage Select pictures it shows; Miyama's without it),
  `thumbnail_4x3` and `thumbnail_16x9` (optional PNG filenames in the stage
  folder, natural square pixels; `custom_stage_thumbs.c` loads them at boot into
  `XBOX_STAGE_THUMB_BASE`, center-crops to `90:64` for 4:3 and `120:64`
  anamorphic for 16:9, applies DOA2U's 4×4 rounded-corner alpha mask, and
  exposes them as `RECOMP_RUNNER_SPRITE_STAGE_THUMB` sprites in the Stage Select
  entry's `+8` and `+0xC` slots; supplying only one file derives the other, and
  omitting both or failing to read a PNG falls back to `thumbnail_stage_id`).
  The overlay menus (Wide Hero and Shattered Glass) show the 4:3 picture and the
  package's name; without a picture they show Random's die.
- **Scene (Milestone 1–2):**
  - `skybox`: model index + optional slow rotation / tint, or borrowed skybox.
  - `models[]`: list of `{model_index, pos, rot, scale, pass, cull, anim}` (so
    authors can place/duplicate/transform props without re-baking geometry).
  - `lighting` (implemented, section 1.4): `ambient` RGB(A) 0..1 (alpha
    ignored); either `sun_dir` + `sun_color` (light 0, directional) or up to 4
    `lights` `{type: off|directional|point|spot, diffuse, pitch, yaw, position,
    attenuation, range, falloff, theta, phi, specular, spin, orbit}` (`pitch`/`yaw` are
    `u16` angles, 65536 = one turn; `spin` is `[dpitch, dyaw]` in `u16` units per update for
    directional lights; `orbit` is `{center, radius, period}` for point lights; unset fields
    take the values every retail row shares); `shadow` (as `shadow_intensity`); `fog` `{color
    0..1, near, far, mode (3 linear, 0 off), density}`. The runner answers
    `stage_light_table_load` (`0x00118570`) and `stage_fog_update`
    (`0x00118c90`) with them; a stage without `lights`/`sun_*` or `fog` keeps
    its unused ID's row. `scenery` lights the stage's own DOA4 materials, not
    the fighters (section 4.1): `sky` and `ground` RGB, up to 4 `lights` as
    above, `fog` `{far, far_color, middle, middle_color, near, amount}`,
    optional `keyframes[]` (`{hold, blend, sky, ground, lights, fog}` looped
    over unsuspended updates, holding then linearly interpolating into the next
    state), and optional `rigs[]` (`{base, amp, period, swap_ground_rb, pulse}`,
    secondary ambient-only oscillating rigs selected per surface; `pulse` is a rig's
    strength in each update after a slam inside `danger_floor`).
    `glow` adds bloom (section 4.1): `threshold` RGB, `gain` RGB (default
    1, all `0` off) and `radius` (blur deviation in 120ths of the screen's width,
    default `4.0`). Only stage materials glow, not the fighters.
  - `wind`: now `effects.wind`, a raw `wind_gust_configure` record (section 2.6).
  - `floor_mirror` (optional): reflection plane Y + alpha for water/polished
    floors using the existing `floor_mirror_*` pipeline.
- **Collision (Milestone 1):**
  - `areas[]`: per-area `{grid_w, grid_h, cell_size, height_scale, base_y,
    min_x, min_z, max_x, max_z, subarea_index, wall_count, allow_fall,
     danger_walls, danger_slam, danger_through, danger_throws, danger_floor, bounce_damage, bounce_z,
     lane, next, ceiling, fighter_lights, mirror_y}`. `danger_floor` is the
     radius around the origin in which a slam on the floor hurts more. `danger_through`: a hit on a danger wall takes the fighter through it into
    `next` at once, as stage 12's walls do (`custom_stage_boundary`, after `0x00107550`); in a decided
    round they are plain walls. `ceiling` stands in for the room's and `mirror_y` for the effects' (section 2.6), and `fighter_lights`
    (as `lighting.lights`; the first also takes `ambient`) for the stage's `lights`, in that area. `allow_fall` is for an area a fall only
    passes through, such as a slope. `bounce_damage` lets such an area's floor throw the body up
    again once, for that much life, but never the last of it, and `bounce_z` is where on it the body comes
    down. `lane` (`[x, z, min, max]`) keeps a falling body between two places along that direction. `next[]` (up to 4 of `{to, min_x, max_z}`)
    is the area a fall from here leads to: the first whose limits hold the
    fighter (`0x001441b0`). A fall starts at a wall of type `0x16`.
    What stands on the floor inside the walls needs grid cells of zone `0xf`: the game tests no wall in
    any other (`0x00146a60`).
  - `area_models[]`: for each area, the models that it alone draws. What none lists, all draw.
  - `starts[]` (up to 8 of `{x, z, yaw, distance}`): where a fight can start, the
    middle between the fighters (`battle_find_spawn_set` `0x000c3db0`). The game
    picks one at random; without any, fights start at the origin.
- **Transitions & hazards (Milestone 3):**
  - `transitions[]`: `{from_area, dx, dy, dz, yaw, swap_slot, mode_override,
    skip_xform, land, follow, posts}` — feeds `stage_area_shift_lookup`. `from_area` is the area being
    entered. `mode_override: 2` stays in the stage; `swap_slot: 1` goes to its partner.
    `land` (`[min_x, max_x, min_z, max_z]`) moves a body that arrives outside it to its edge.
    A body off a floor that bounces lands in it, a meter beside each of `posts` (up to 4 x).
    `follow` does so with the other fighter, who comes after (`0x0014b010`).
  - `partner`: the folder name of the stage below. Both take a stage id, and the
    game loads the lower one into the other slot. If it is not installed, the upper
    stage's drops become walls.
  - `lower: true`: a stage that only a fall reaches. Stage Select leaves it out.
  - `breakables[]`: `{wall_type_or_id, intact_model, broken_model, sfx_id,
    unlock_area}` — feeds `FUN_0014a260`.

### 2.2 Required runtime hooks in `recomp-runtime/`

A new module (`recomp-runtime/custom_stages.c` + `custom_stages.h`) registers
alongside `stage_select.c` and `mod_loader.c`:

1. **Dynamic stage ID allocation:**
   - Start with the 5 contiguous unused IDs (`66..70`) for zero-risk bring-up
     (already within `< 0x47`), then expand to `71..254` by guarding every table
     index lookup (`FUN_00149f50`, `FUN_00149f90`, `FUN_0014c4a0`,
     `FUN_0014c430`, `FUN_000d46f0`, `stage_task`).
   - Assign deterministic stage IDs from sorted mod order (`mods/order.txt`) so
     `mod_loader.c`'s existing mod-manifest match check keeps online peers in
     sync.
2. **Stage Select & mode integration (`recomp-runtime/stage_select.c`):**
   - `stage_select.c` already hooks all 8 Stage Select and random/Time Attack
     pool functions (`0x135410`, `0x1354a0`, `0x135510`, `0x135580`, `0x1357f0`,
     `0xc4410`, `0xc7c80`, `0xc7fd0`).
   - Generalize its single `MIYAMA_ENTRY` pattern into a dynamic list of custom
     stage entries stored in the reserved kernel data page (so rollback
     snapshots restore selection state automatically).
   - Render custom stage names via `game_hud_text.c` / overlay fallback and
     custom thumbnails via `texture_pack.cpp` or a dedicated thumbnail hook.
3. **Host-backed loader (`stage_slot_load_step` `0x000d42c0` & `FUN_000d46f0`):**
   - When the requested stage ID is a custom stage, bypass the AFS file-ID
     lookup, read `stage.xpr` and `collision.bin` directly from the mod folder
     into the active slot buffer (implemented: the `.xpr` header goes there, and
     its data section to a 48 MB block per slot at `XBOX_STAGE_DATA_BASE`,
     above guest RAM, with the resources' offsets moved to match), run
     `xpr_bank_load`, and fire `custom_stage_callback2(slot, 1)`.
   - Forward `FUN_000d46f0` (SFX bank) and `FUN_0014a0f0` (reverb) to the
     manifest's `sfx_bank_stage_id` and `reverb_preset`.
4. **Generic stage descriptor (`stage_task` `0x0014c610`, `FUN_0014c4a0`,
   `FUN_00149f50`, `FUN_00149f90`):**
   - `custom_stage_init`: apply lighting, fog, wind, shadow intensity, and reset
     breakable/animation timers (stored in guest RAM / kernel page for rollback
     determinism).
   - `custom_stage_update`: loop through manifest `models[]`, push/transform
     matrix stack, and call `model_draw(g_stage_model_table[slot][idx])`;
     optionally run skybox rotation and floor mirror pass.
   - `custom_stage_callback2`: handle `msg 1..4` cleanly.
5. **Data-driven ground & collision binding (`FUN_00143b10`, `FUN_00144660`):**
   - When the active stage ID is custom, populate `g_stage_ground` (`0xe0d690`)
     and `_DAT_00e0d658` / `DAT_00e0d65c` from the active area's manifest fields
     instead of running a hardcoded per-stage C function.
   - `stage_floor_height_at`, `floor_zone_at`, `stage_object_distance`, and
     `stage_object_pick` then work unmodified out of the box.
6. **Data-driven transitions & hazards (Milestone 3):**
   - Hook `stage_area_shift_lookup` (`0x00100e50`), `stage_area_allows_fall`
     (`0x00101d60`), `FUN_0014a260` (wall/prop impact callback), and partner
     stage lookups (`DAT_00695978`) so multi-tier custom stages and breakable
     walls require zero C code per stage.

### 2.3 Authoring toolchain (two workflows)

Because `xpr_bank_decrypt` accepts unencrypted `"XPR0"` files and the model and
collision formats are compact and well-defined, two creator workflows are
practical:

1. **Kitbash workflow (fastest to ship):**
   - A Python CLI (`tools/stage_kitbash.py`) extracts individual models and
     textures from the user's own DOA2U disc's stage XPRs (after decrypting with
     `FUN_00289da0`'s algorithm), repacks selected models + textures into a new
     unencrypted `stage.xpr`, and compiles a JSON/PNG heightmap + 2D polygon
     wall list into `collision.bin`.
   - Zero 3D-modeling barrier: creators pick a skybox from Stage A, floor/walls
     from Stage B, props from Stage C, paint a heightmap/wall boundary, and tune
     lighting/fog in `stage.json`.
2. **Full 3D / Blender workflow (for original geometry):**
   - A glTF 2.0 → unencrypted XPR0 compiler (`tools/gltf_to_stage_xpr.py`) packs
     meshes into Xbox D3D8 vertex/index buffers + DXT1/DXT5/A8R8G8B8 textures +
     the `0x80000000` model table chunk, and exports collision meshes/splines
     directly into `collision.bin` (rasterizing floor meshes to the 12-bit+4-bit
     heightmap grid and sampling wall polylines into 8-byte `StageWallSegment`
     records).
   - A lightweight companion editor (or Blender add-on + hot-reload keybind in
     the runner) lets creators iterate live with the port's existing Free Camera
     (`docs/free-camera.md`).

### 2.4 Rollback and netplay constraints

- **Determinism:** Every mutable piece of custom stage state (animation frame
  counters, breakable flags, active area) must live in guest RAM (or the
  reserved kernel page snapshotted by `guest_snapshot.c`) and advance only from
  `g_game_mode_frame_counter` / fight ticks, never wall-clock time.
- **Online matching:** `mod_loader.c` already restricts netplay pairing to peers
  with matching mods. Keeping custom stages inside `mods/` and hashing their
  manifests + assets into the mod fingerprint ensures both peers map the same
  stage ID to the same stage.

### 2.5 Implementation milestones

| Phase | Scope | Estimated effort |
| --- | --- | --- |
| **Phase 1: MVP runner** | Hook IDs `66..70`, generic single-area `stage.json` + unencrypted `stage.xpr` + `collision.bin`, Stage Select entry, verify flat arena fight | 1–2 weeks |
| **Phase 2: Kitbash & glTF tools** | XPR0 unpack/repack tool, glTF → XPR0 + collision compiler, lighting/fog/wind/skybox/audio manifest fields, custom thumbnails | 2–3 weeks |
| **Phase 3: Hazards & multi-tier** | Hook `stage_area_shift_lookup`, `stage_area_allows_fall`, partner loading, breakable walls (`FUN_0014a260`), floor reflections | 2–4 weeks |
| **Phase 4: Creator UX** | Blender export add-on or standalone stage builder UI, live hot-reload, sharing/packaging validation | 2–4 weeks |

### 2.6 Stage effects (`effects`)

`stage.json`'s optional `effects` object adds the effects a stage's own code
would run. `recomp-runtime/custom_stage_effects.c`,
`recomp-runtime/custom_stage_ribbons.c` and
`recomp-runtime/custom_stage_particles.c` run them from `custom_stage_update`
(the `0x0025ee10` hook) and draw through the game's own calls: `model_draw`
(`0x00288aa0`), `model_draw_faded` (`0x00288e40`, flags `0x400`: every block to
the sorted alpha list, as retail fades do), `model_draw_faded_nocull`
(`0x002890f0`, flags `0x400`), `render_set_blend_mode` (`0x00289980`:
`SRCALPHA/ONE` for additive arcs, restored to `SRCALPHA/INVSRCALPHA`),
`model_set_depth_and_list_mode` (`0x002864d0`), `model_scale_bounding_spheres`
(`0x002863e0`), `light_set` (`0x00285be0`), `ambient_set` (`0x00285d00`),
`lights_commit` (`0x00285ec0`, under the camera matrix as `stage_lights_commit`
`0x00116bc0` does) and `wind_gust_configure` (`0x0026b130`).

Time is the count of stage updates the game ran while
`g_stage_tasks_suspended` (`0x00e0d7b8`, `stage_task`'s copy of
`g_game_tasks_suspended`) was clear since the stage loaded. That count, the
fade alphas, the storm state, the ribbon pool (`+0x2000`), the dust particle
pool (`+0x8000`) and their xorshift random states live in the slot's 256 KB
work buffer (`g_stage_slot_work_buffers` `0x0087d094`, 20-byte stride), which no
unused stage ID uses, so a rollback rewinds them with the rest of guest RAM. A
slot load starts them over. No host clock or host random number is read.

| Key | Fields | Runtime |
| --- | --- | --- |
| `fade` | `reach` (no test while the eye is nearer the origin), `rate` per update, `cut` (an eye or target move this far snaps instead), `near` (added to the near plane's reach), `pieces[]`: `model_index`, `min_alpha`, `sphere` `[x, y, z, r]`, occluder `vertices` and `triangles` in stage space | A placement whose model is a piece fades out while a segment from the eye (`g_view_eye_x/y/z` `0x0087ad6c` / `0x0087ae20` / `0x008783e8`) to either fighter's camera focus point (`g_fighter_camera_focus` `0x008793f0`, stride `0x200`: `camera_mode8_update` `0x00046b90` copies it where DOA3's camera copies `0x00480290`, the point DOA3's fade reads) crosses its occluder, or the eye is within `g_camera_near_plane / g_view_half_cos_x + near` of it, and back in otherwise. It is drawn opaque at 1, faded below, not at 0. |
| `flipbooks[]` (up to 64) | `frames` (models), `period`, `scene` and `mirror` (both default `true`: `scene: false` draws only in the mirror image and enables the mirror pass; `mirror: false` leaves it out of the mirror image), `clear` (meters: an instance is left out while the camera is nearer than that to its `pos`, on the level), `rot` (degrees), `spin` (degrees per update), `rot_order` (the order the rotation matrices multiply after the scale; a placement's `rot` is `xyz`), `wobble` (degrees per axis) and `wobble_period`, `instances[]` (up to 64): `pos`, `rot` (degrees, added to `rot`), `scale`, `phase`, `fade_model` (takes that fade piece's alpha), `blend_into` (a model) | Each instance draws `frames[(phase + t) % period * len(frames) / period]`, rotated by `rot + instance.rot + spin * t + wobble * sin(2π ((phase + t) % wobble_period) / wobble_period)`. With `blend_into`, for cloth, the positions and normals of that model are set between those of the frame and the next one, and it is drawn instead; all have the same vertices, 32 bytes each. An instance that fades needs a model of its own, because faded models are drawn at the end of the frame. |
| `mirror_y` | the height of the mirror's plane | The mirror pass reflects the camera there. Without it, in the game's own plane. |
| `projectors` | `model_index`, `origin`, `target_y`, `dist_min`, `dist_max`, `half_size`, `vel_min`, `vel_max`, `init_vel_max`, `step`, `sequences[]` (`[start, count]` into the model's texture records), `lights[]` (up to 2: `{base, amp, period}`) | Moving additive spotlights (`recomp-runtime/custom_stage_lighting.c`, guest work buffer `+0x14000`). Sweeps each beam around Y, steps its sequence every `step` updates, re-aims near the camera yaw when a sequence ends, oscillates its RGBA color, publishes world-space projection rows into `recomp_stage_scenery.projectors`, and draws `model_index` (skipped when `recomp_live_skip_hidden_draw()`). |
| `props[]` (up to 32) | `kind` (`"swing"`, `"break"`, `"shatter"` or `"door"`: a wall that makes half a turn about y each time the fight's area changes; `turn[]`, up to 64, is its angle in degrees at each update), `axis` (`"x"`, `"y"`, `"z"`), `models[]` (up to 4), `pos`, `rot`, `scale`, `rot_order`, `trigger_pos`, `trigger_radius`, `ambient_amp`, `ambient_period`, `phase`, `impulse`, `stiffness`, `damping`, `max_angle`, `fall_angle`, `fall_accel`, `fall_slide`, `walls` (`[first, count, type]`, and the area's `wall_count` on a stage with several areas), `trigger_half`, `fall_drop`, `fade_model`, `mirror`; for `"shatter"` `broken_models[]` (up to 4), `shards` (base64, `custom_stage_props.h`; up to 2,048 in a stage), `shard_life`, `wall_stays`, `sound`, `sound_pos` and `land_sound` (events of `sounds.json`) | Interactive rollback-safe stage props (`recomp-runtime/custom_stage_props.c`, state at `+0x10000` in the slot work buffer). `"swing"` props combine an ambient sine sway with a damped pendulum impulse when a fighter hits, knocks down, or moves closely past `trigger_pos`. `"break"` props topple toward `fall_angle` with `fall_slide` on fighter impact within `trigger_radius` and reset upright when a new round's fight starts. One with `walls` stands on those segments of the area's wall table (axis `"x"`: along `x`, axis `"z"`: along `z`): a fighter knocked into it within `trigger_half` of its middle breaks it, it falls away from them, and its segments get type `0`, which nothing collides with, until it stands again. `fall_drop` is how much lower the floor lies on the side `fall_angle` turns to. Props with the same first segment break together. A `"shatter"` prop breaks when a fighter is knocked into its `walls` within `trigger_radius`, from any side: `broken_models` take the place of `models`, the `shards` fly up from where they start, bounce off the ground once and lie there flat for `shard_life` updates (1,800), and it rocks by `max_angle`. It stays broken for the match, and its walls open unless `wall_stays`. One that rocks can be hit again: each of the first 6 hits throws down some of what still lies on it, and later ones only rock it. What lies on it fades with it. A shard's model has its origin under its middle and its thinnest side up. |
| `actors` | `rigs[]` (up to 8: `models[]`, `parents[]`, `binds[]`), `clips[]` (up to 32: `frames`, `step`, `bones`, `keys` as base64), `reactions[]` and a vendor's `idle` and `still` (`[clip, updates]`), `vendors[]` (up to 8: `rig`, `prop`, `pos`, `yaw`), `chickens` (`rig`, `prop`, `clips[]`, `homes[]`, `scatter`, `roam`, `walls_of`), `gull_frames[]`, `flocks[]` (up to 4: `count`, `center`, `stretch`, `turn`, `radius`, `height`, `speed`), `crowds[]` (up to 16: `rig`, `clips[]`, `clear`, `orbit` as radius and yaw, `spin`, `members[]` of up to 16 `[x, y, z, yaw, phase, fade_model]`), `hoppers[]` (up to 4: `rig`, `clip`, `fade_model`, two `perches[]` with `pos`, `yaw`, `time` and `steps[]` of `[from, to, clip, start, blend, x, y, z, turn, own]`) | People and animals (`recomp-runtime/custom_stage_actors.c`, state at `+0x15000` in the slot work buffer), drawn bone by bone, in a new pose every update. A clip's keys hold the root's place in 1/2048 m and each bone's turn as a quaternion. A crowd's members play its clips in turn from their `phase`; this needs no state. With an `orbit` they walk around their place at `spin` degrees per update. They are left out nearer the camera than `clear`, and from the mirror image. A hopper plays its `clip` until a fighter is within 1 m, then follows the steps of the second perch, and the first one's when both fighters are 1.5 m away. Vendors idle until their `prop` breaks, and then play reactions at random. Chickens leave the `prop` that breaks, walk, run, peck and rest, keep apart, and turn from walls and fighters. Each gull has an ellipse, a height and a speed of its own. |
| `loose` | `balloons[]` (up to 4 groups: `cart_models[]`, `pos`, `yaw`, `string_model`, `walls`, `sound`, `items[]` of `[model, x, y, z, string]`, `touch`, `pop_sound`, `fall_areas[]`, `lift`, `drift`, `drift_time`, `fade_model`), `coconut_model`, `palms[]` (up to 4: `foot`, `top`, `walls`), `palm_walls_of` | What comes loose (`recomp-runtime/custom_stage_loose.c`, state at `+0x16000`). Tied balloons lean along the wind (`custom_balloon_lean`). A fighter knocked into a group's `walls` rocks its cart and cuts some balloons, which fly off. Those of a `touch` group a fighter pops or cuts by touching them. Without `items` a group only sounds. A palm that a fighter is knocked into drops one of its two coconuts, which falls towards who stands near and hits them for 10. |
| `light_pool[]` | light objects as in `lighting.lights`, plus `ambient` | Lights for rigs. |
| `light_rigs[]` | `models`, `lights` (four pool indices, `-1` for the stage's light), `flash_lights` (the same during a storm flash) | A placement whose model a rig names is drawn under those four lights (the scene ambient from light 0's), then the stage's are committed back. |
| `storm` | `delay`, `cooldown`, `chance` and `far_chance` (one in N updates), `duration`, `flash_frames`, `flash_fade`, `flash_peak`, `flash_height`, `strikes[]` and `far_strikes[]` points, `flash_light` and `dim_light` (pool indices), `ambient_dim`, `flash_base`, `flash_flicker`, `light_dim` | After `delay` updates and `cooldown` since the last, a strike may fall on the point most in front of the camera. While it lasts, stage light 0 shines straight down at `(flash_base + flicker × flash_flicker) × t`, the ambient dims by `ambient_dim × t` and lights 1–3 to between `light_dim` and 1 (`t` is the strike's remaining updates over `flash_peak`, at most 1). The flash pool light moves over the strike and flickers, then fades over `flash_fade`; the dim one fades back in. A near strike lets fade pieces fade out whole. |
| `arcs` | `orb_model`, `thin_models[4]`, `thick_models[4]`, `sphere_scale`, `gaps[]` (`pins[6]` in world space, `fade_models[]`), `pylons[]` (`pos`, `gap_index`), per-mode width/jitter/orb-scale/segments/lifetime for `ambient_*`, `fence_*`, `branch_*`, `bolt_*`, plus `ambient_chance`, `ambient_sag`, `bolt_top_y`, `far_bolt_segments`, `far_fork_segments`, `far_fork_min`, `far_fork_max` | Procedural billboarded electric-arc ribbons (`recomp-runtime/custom_stage_ribbons.c`): ambient pylon sparks (`1 in ambient_chance` per update), 3 parallel charged fence arcs per visible gap during near strikes, sky-to-pylon near strike bolts + branching pylon arcs, and multi-fork far sky bolts synced to `storm`. Drawn additively (`render_set_blend_mode` `0x00289980` `SRCALPHA/ONE`) via `model_draw_faded_nocull` (`0x002890f0`) with depth writes disabled; gaps hide while any of their `fade_models` has alpha `< 1.0`. |
| `wall_burst` | `flash_model`, `arc_models[]` (up to 8), `shard_models[]` (up to 6), `shards` (up to 128) | What a fighter sets off by a danger-wall hit (wall state `4`) or a slam inside `danger_floor` in DOA4's Crash Club (`recomp-runtime/custom_stage_hazards.c`, state at `+0x13000` in the slot work buffer): a white disc for 20 updates and a disc of lightning for 40 on the wall behind them, facing the stage's origin, or flat on the floor under them, and glass that flies inward (from the floor: every way) and drops to the floor. It plays the event `wall_burst` or `floor_burst` and puts `projectors` out for 10 updates, which fade back in until the 25th. |
| `particles` | `frame_models[16]`, `cloud_model`, `speck_models[2]`, `scale_factor`, `cloud_sphere_scale`, `presets[7]` (`times[3]`, `velocities[3][3]`, `scales[5][2]`, `alpha`, `alpha_mul`, `t_grow`, `t_fade`, `life`), `ambient` (`t_min`/`t_max`, `v_min`/`v_max`, `s_min`/`s_max`, `alpha`, `alpha_mul`, `t_grow`, `t_fade`, `life`, `spawn_radius`, `spawn_rate`, `spawn_offset`), `water_y`, `ring_models[]` (up to 15), `splash_models[]` (up to 4: foam, mist, streaks, droplets), `shore` (up to 16 `[x, z, z]`: where the wet sand starts and where the sea does, which lies towards `-z`) | Shared floor-dust and ambient wind-dust particle pool (`recomp-runtime/custom_stage_particles.c`, up to 64 active puffs). Spawns fighter foot/hand/body dust from DOA2U bone velocities against `g_stage_ground` (`0x00e0d690`) and ambient drifting wind dust + tumbling specks around the camera target. Steps 3-phase eased velocity, 4-phase eased billboard scale, alpha growth/fade, camera-distance fade (`1.5..3.0 m`), and back-to-front sorted billboard draw via `model_draw_faded_nocull` (`0x002890f0`). `splash_models` are what feet, knees and bodies throw up in the water (`recomp-runtime/custom_stage_splash.c`, up to 64 splashes at `+0xb000`). On a stage with a `shore`, the game's own steps (`0x000e5b60`) and falls (`0x000e5ad0`) play the events `sand_step`, `sand_land_soft` and `sand_land_hard` on wet sand, and `water_step`, `water_land_soft`, `water_land_hard` and `water_fall` in the sea. Where the floor is lower than `water_y`, a fighter raises a ring that grows over the surface, one model after another, and drops instead of dust. |
| `traffic` | `interval`, `chances[]`, `vehicles[]` (`models`, `count`, `wheel_models`, `wheels[]` as positions on the vehicle, `wheel_spin` in degrees per update, `hit_low` and `hit_high` as the corners of the box that hits, `body_low` and `body_high` as those of what is drawn (none: the same), `hit_direct`, `hit_damage`, `siren`), `lanes[]` of segments (`from`, `to`, `from_tangent`, `to_tangent`, `frames`, `swerve` as the first and last update to change lanes in and the other lane), `swerve` (`ahead`, `aside`, `every`, `frames`, `advance`) | Vehicles drive the lanes. On an empty road one starts at once. Otherwise one starts by a chance of 1 in `chances[driving - 1]` per update, at least `interval` updates after the last. A vehicle hits a fighter when one of the six bones that DOA4 tests (`0x82bceb08`) is in its box. Nearer the vehicle's middle than `hit_direct` it is a hit from the front, else one from the side. Section 4.1 says what a hit does. With `swerve`, a vehicle looks each `every` updates for a fighter at most `ahead` metres before it and `aside` metres beside its middle, and then takes `frames` updates to reach the other lane, where it is `advance` updates farther on. Vehicles play the events `car_engine` and `car_siren` (loops), `car_passing`, `car_tires`, `car_horn`, `car_hit` and `car_graze` of `sounds.json`, where it has them. `hit_damage` 0 or none: no hits. The traffic starts over when a round's fight starts, seeded from the fight's own random state, and steps and hits before anything is drawn, so both online players see the same vehicles and hits. Active vehicles finish driving off without new spawns during KO slow-motion, tag partner swaps and KO replays, and the road is cleared during intros, cutscenes, winposes and result screens; Stage Select previews and saved replays drive without hitting fighters. |
| `rain` | `near_min`, `near_max`, `far_min`, `far_max`, `fade_step`, `lanes[]` (`cylinder_model`, `sheet_model`, `cylinder_graze`, `sheet_graze`, `sheet_yaw`, `stations[]`), `fixed[]` (`model`, `pos`, `yaw`, `graze`, `distance_fade`) | Camera-sorted falling rain and mist curtains (DOA4 Casino Street `0x825b9508`, `0x825b9b00`, `0x825ba160`). Each lane sorts its stations by XZ distance in front of the camera (`rank 0` fades across `near_min..near_max`, `rank 1` ramps to 1 by `fade_step`, `rank 2` crossfades with `rank 0`, farther ranks fade out) and draws its cylinder and sheet models with distance and grazing-angle fading; fixed curtains draw at fixed positions. Per-station fade alphas live at `+0x0b00` in the slot work buffer. |
| `room` | `ceiling` (stage space, optional) | For a closed room with nothing drawn outside (`recomp-runtime/custom_stage_room.c`). The game's camera modes (`0x0003c8d0`, `0x0004b4e0`) see no walls there: beside one they change sides up to twice a second. What they ask for is then fitted between the walls and under `ceiling`, in every mode, in place of `camera_constrain_to_stage` (`0x00039390`). A view with less than 3.3 m of room turns smoothly to a side with more, and cuts to a better one at most every 5 seconds. A view brought nearer keeps its tilt and gets a wider angle. Each camera's state is at `+0x3f000` in the slot work buffer. Needs walls of a type that holds the camera (section 1.3), such as `0x13`. |
| `vault` | `rails[]` (up to 8, `[x0, x1, z0, z1]`: a low wall along `z` with a floor on both sides), `motions[]` (up to 32, `[fighter, near record, near script, far record, far script]` as offsets in `collision.bin`; the first also serves a fighter that has none) | A way over a wall inside the arena (`recomp-runtime/custom_stage_vault.c`, section 4.1). A fighter knocked straight into a rail flips over it, and one who dashes or runs at it vaults it. No wall stops either until they are past it. A motion record is 44 offsets of a motion's channels, from the file's start; loading makes them addresses. The state is at `+0x3ec00` in the slot work buffer. |
| `wind` | 52 bytes of hex: a `wind_gust_configure` record (`g_stage_wind_records` `0x007adb80` holds the retail ones) | `wind_reset_for_stage` (`0x0026b300`) runs as retail, then configures this record. Its fields are not named here: DOA3 and DOA2U read the same layout. |

---

## 3. Porting stages from DOA3 to DOA2U

Static analysis of `/DOA3-default.xbe` confirms that **DOA2U is a direct
evolution of the DOA3 engine** (which itself evolved from DOA2). In fact, DOA3's
partner-stage table (`DAT_00309c68`) still holds DOA2's original stage pairs in
slots `0..49`, with DOA3's own stages appended at IDs `0x32..0x4d` (`50..77`).

### 3.1 Side-by-side comparison (`/DOA3-default.xbe` vs `/DOA2.xbe`)

| Subsystem | DOA3 (`/DOA3-default.xbe`) | DOA2U (`/DOA2.xbe`) | Porting impact |
| --- | --- | --- | --- |
| **Files per stage** | Retail discs ship **2 files** inside the AFS archive: `.xpr` (already embedding the model chunk, VBs, and textures) + `_dat.bin` (`.tgx`/`m.tgx` strings in the XBE are unused dev/legacy paths) | **2 files**: unified `.xpr` (XPR0 textures + VBs/IBs + `0x80000000` model chunk) + `_dat.bin` | **Medium:** Offline converter repacks DOA3's embedded models (or optional `.tgx`/`m.tgx`) into a DOA2U XPR0 |
| **Model runtime header** | Fixed 4-stream `0x60`-byte header (`FUN_00155fe0`): 4 fixed VB/IB pairs at `+0x10..+0x4c`, bounding sphere at `+0x50`, blocks at `+0x60`, `tex_count` at `+0x68`, multi-strip lists; model offsets count from chunk data `- 0x14` | Variable N-stream `0x20 + 0x20*N` header (`model_draw` `0x288aa0`): `2*N` 16 B VB/IB descriptors, blocks with `tex_count` at `+0x64` and indexed strips (`0x80 + 16*tex_count`); model offsets count from file start | **Medium:** One-time converter translates DOA3 streams/materials/strips into DOA2U's `0x80000000` chunk while keeping VB/texture payloads byte-for-byte |
| **Textures** | Xbox D3D8 XPR0 (swizzled DXT1/DXT3/DXT5/A8R8G8B8) | Xbox D3D8 XPR0 (same NV2A texture formats) | **Low:** Texture payloads transfer byte-for-byte; re-emit XPR0 headers |
| **Heightmap / zone grid** | `_dat.bin[0]`: `uint16_t[W*H]`, low 12 bits height, top 4 bits zone: bit 3 asks for a camera wall test, bits 0..2 are the floor material (`stage_zone_wall_at` `0xd6170`, `floor_zone_at` `0xd4410`); hardcoded bounds in `FUN_000d5700` → `FUN_000d2800..` | `_dat.bin[0]`: identical 12-bit height + 4-bit zone grid, but only zone `0xf` asks for the wall test (`stage_zone_wall_at` `0x146a60`, `floor_zone_at` `0x1448c0`) | **Very low:** Copy the heights; map zones `8..15` to `0xf` (else the camera passes walls); supply grid dimensions/bounds in `stage.json` |
| **Wall segments** | `_dat.bin[1]` **8-byte `float2` `(x, z)`** verts (`FUN_000d44c0`/`FUN_000d45d0`) + `_dat.bin[2]` 8 B `{u16 v0, u16 v1, u16 yaw, u8 type, u8 pad}` (`FUN_000d5980`); colliding walls are `8..253` (`0..7` & `0xfe` skipped) | `_dat.bin[1]` **12-byte `float3` `(x, y, z)`** verts (`bone_segment_distance` `0x144940`/`stage_object_distance` `0x144a90`) + identical 8 B segments; colliding walls are `15..253` (`0..14` & `0xfe` skipped) | **Low:** Expand each `(x, z)` wall vertex to `(x, 0.0f, z)` and remap DOA3 `wall_type` (`8..253` → DOA2U `15..253` preserving camera pass-through classes) |
| **Stage RAM slots** | 2 slots (`DAT_0048e611`, `DAT_00484d74[2]`), partner table `DAT_00309c68` (`0x34→0x42`, `0x35→0x3c`, `0x36→0x40`, `0x3f→0x43`, `0x49→0x4d`) | 2 slots (`g_stage_slot`, `g_stage_ids[2]`), partner table `DAT_00695978`, 6 MB XPR + 512 KB BIN per slot | **Low:** Same dual-slot design; host-backed custom loader removes the 6 MB cap if a DOA3 stage is larger |
| **Stage dispatch** | Hardcoded `switch(stage_id)` in `FUN_000df960` (update/draw), `FUN_000dee00` (events), `FUN_000de6b0` (unload) | `g_stage_descriptors[71]` (`{init, update, callback2}`) + `PTR_PTR_006e3360` | **High for bespoke stages:** Per-stage C code cannot run as-is; must map onto the generic stage runner or be reimplemented |
| **Stage-ID branches** | 155 functions reference `DAT_00484d74` (`g_stage_ids`), 283 reference `DAT_0048e611` (`g_stage_slot`) | 191 functions reference `g_stage_ids`, 740 reference `g_stage_slot` | **High for gimmicks:** Slopes, snow/foliage/water shaders, breakable setpieces, and stage-specific cameras differ per stage |

### 3.2 How hard is porting DOA3 stages?

Because the **Stage Creator Mod's generic stage runner** and a **DOA3 `.tgx` +
`.xpr` + `_dat.bin` → custom stage bundle converter** solve the exact same
problem, difficulty breaks cleanly into three tiers:

1. **Simple / flat / enclosed DOA3 stages — Moderate (1–2 weeks for the first
   converter, then ~1–2 days per stage)**
   - Once a Python importer parses DOA3's `.xpr` + `.tgx` + `m.tgx` + `_dat.bin`
     (from the user's own DOA3 disc, just like `tools/import_soundtrack.py`
     imports DOA3 music) and emits a Stage Creator bundle:
     - Geometry, textures, UVs, heightmap, and wall boundaries carry over
       mechanically (with `wall_type` remapping and bounds extracted from
       DOA3's `FUN_000d5700` ground-bind table).
     - Lighting, fog, skybox, and basic static/looping props run through the
       generic stage runner with minimal per-stage tuning.
2. **Multi-tier DOA3 stages with falls or breakable walls — Moderate-to-Hard
   (depends on Stage Creator Phase 3 + per-stage transition tuning)**
   - DOA3's paired multi-tier stages (`0x34→0x42`, `0x35→0x3c`, `0x36→0x40`,
     `0x3f→0x43`, `0x49→0x4d`) use the exact same dual-slot `(dx, dy, dz, yaw)`
     shift model as DOA2U, so once Phase 3 data-drives `stage_area_shift_lookup`
     and `stage_area_allows_fall`, standard vertical drops port cleanly.
   - Breakable barriers/objects require hooking `FUN_0014a260` and authoring
     intact/broken model states and hit triggers in the manifest.
3. **Signature DOA3 gimmick stages (long snowy slopes, heavy interactive
   foliage, multi-stage cascading slides, water/reflection/weather setpieces,
   custom pixel/vertex shaders) — Hard (weeks per stage)**
   - DOA3's steep/curved slope physics, deep-snow footprints/particles, custom
     NV2A register-combiner water/ice/foliage shaders, dynamic vehicles/animals,
     and stage-specific camera rails are hand-coded in DOA3's per-stage C
     functions (`0x000e0000..0x00153000`).
   - Porting those faithfully means either simplifying them to static/standard
     DOA2U equivalents or hand-porting each stage's update/effect logic into
     native C callbacks inside `recomp-runtime/` (keeping everything
     deterministic for rollback).

### 3.3 Recommended path forward

Build the **Stage Creator Mod first**, and treat **DOA3 stage porting as an
importer targeting the Stage Creator bundle format** (using the user's own DOA3
disc, mirroring `tools/import_soundtrack.py` and `tools/import_doa4_voices.py`
to preserve clean-room custody):

1. Build **Stage Creator Phase 1** (generic single-area stage runner + Stage
   Select hook + unencrypted XPR0 & `_dat.bin` loader).
2. Write the **DOA3 asset converter** (`.xpr` + `.tgx` + `_dat.bin` → Stage
   Creator bundle) against one simple flat DOA3 stage as the first real-world
   stress test of the runner.
3. Add **Phase 2–3** (kitbash/glTF tools, lighting/skybox/water/particles,
   data-driven multi-tier shifts and breakables), which unlocks both
   community-made stages and the bulk of DOA3's multi-tier roster at the same
   time.

## 4. Converting stages from DOA4

`tools/convert_doa4_stage.py <doa4.iso> --stage POL --out
mods/doa4-stages/stages/doa4-pol` writes a custom stage folder (section 2.1).
Importing a DOA4 disc runs it with `--all`, which makes the eight folders the
runtime has stage ids for, and notes them in `mods/.doa4-stages.json`; raise
`DOA4_STAGES_LAYOUT` in `optional_discs.py` to have players' stages made again.
`tools/inspect_doa4_stage.py` prints what a stage file holds. All 24 stage files
convert with their full textures. Seven have an arena fitted to their floor and
have been played; the others get a small default arena:

| Code | Name | Code | Name |
| --- | --- | --- | --- |
| `AQU` | Tatami | `POL` | Opera House |
| `CP` | Casino Street | `RAY` | The Crash Club |
| `KYR` | Kyoto Room | `TS2` | Temple Hall |
| `NY` | Dojo | `MK` | Seaside Market, with `MK2`, the beach below it |

Convert `MK` and `MK2` into folders named `doa4-mk` and `doa4-mk2`. Together they
take two of the eight custom stage ids. Their floors and walls come whole from
`S*_DAT.BIN` (`tools/doa4_collision.py`). To fit another flat one, add its outline to `ARENAS` (convex, clockwise from above) and
its name to `DOA4_STAGE_META`. `origin` moves a stage
whose fight is not at its origin.

- **Draw states.** A DOA4 draw carries fog (`+0x34`), blend (`+0x50`, factors
  at `+0x54` and `+0x58`), alpha test (`+0x60`) and cull (`+0x70`) flags.
  Blended draws become type `3` blocks sorted by their own sphere. Blended
  draws without an alpha test leave depth unwritten.
- **Buffers.** A vertex declaration's third dword is its index buffer. Its vertex
  buffer is in the stream record after the elements. They differ on most stages.
- **Materials and light.** Layers, highlights, reflections, normal maps, glows,
  lights and fog are DOA4's (section 4.1).
- **Hierarchy.** The `Hie` block places each object. A node alone in its tree is
  scenery and takes its matrix. Trees of several nodes are the rigid-bone joints
  of animals and spectators, which DOA4 animates from `S<CODE>_DAT.BIN`
  (section 4.1); unconfigured actor trees are left out.
- **Loose props.** Breakables, debris and effect sprites are modelled around the
  origin and placed by code. An object that would stand where the fight starts
  is left out. So `PRO` has no ring and `DAN` and `HEL` have no floor.
- **Opera and Kyoto Room arenas.** DOA4 fights in neither. Stage Select (`0x82c22ac8`), the random stages
  (`0x82c54f40`), the attract fights (`0x82c6cbe0`) and the fights of every story (`0x82c53ba0`) leave out `0x1c` and
  `0x29`; `0x29` is only in story scene `0x3b`. So DOA4 has no ledge, fall or edge throw there to convert. The Opera's
  arena is all of the stage that is drawn, from its front edge to the first step of the grand stairs and between the
  balustrades. Its marble rises from the middle outward in steps of 0.09, 0.17 and 0.23 m, and the height grid is made
  from that floor. Kyoto Room's arena reaches its drawn walls, 5 m by 6 m.
- **Opera floor.** DOA4 draws mirrored statues under a shader-35 floor whose
  first texture supplies its opacity (role `6`, section 4.1), as Casino Street
  does over its water sheet. Such floors are type `1` blocks, so the fighters'
  shadows, which draw later, stay on top of them.
- **Rooms.** The camera often stands behind a wall, since most arenas reach to
  the walls. DOA4 can have a whole room in one object, so what stands behind each
  side of the arena is cut out and joined into its own objects. A side hides
  while the camera is behind it (`effects.fade`, section 2.6). Floors stay; what lies
  flat 0.3 m or more up, as the top of a rail does, hides with its side.
- **Closed rooms.** Nothing is drawn outside `KYR` and `NY`, so a hidden wall
  would show a black void there. DOA4's fight camera (`0x8231f450`) casts a ray from
  its target to its eye, stops the eye at the first wall (`0x82542628`), and picks
  another angle when that brings it too near a fighter. DOA2U's
  `camera_mode8_update` (`0x00046b90`) does the same, but skips walls of
  type `0x12`. So these two stages get walls of type `0x13` and `effects.room`.
  DOA2U's own hold only shortens a view: a replay 10 m away at 22 degrees looked down
  at 58 to 73 degrees from 2.6 m, and the fight camera changed sides 17 to 37 times a
  minute. `effects.room` therefore fits the view itself.
  Its `ceiling` is a chosen height, under Kyoto Room's ceiling and under the
  partitions between the Dojo's rooms, which would hide a fight behind them.
- **Crash Club floor.** The dots under the glass (`obj 171`) are drawn before the
  neon grid (`obj 192`), as in DOA4, so they do not cover it.
- **Tatami.** `AQU` holds two mats (`obj 2` detailed, `obj 1` flat LOD) and a
  sky dome (`obj 0`, left out); DOA4's `0x8256c450` tiles the mats across `[-128, +128] m`
  around the camera, and the converter reproduces that grid (`obj 2` within
  `50 m`, `obj 1` beyond `50 m`).
- **Not converted.** The camera is DOA2U's, not DOA4's. Depth of field and
  color levels are not used on these stages; glow is converted (section 4.1). The walls in
  `COLLISION_WALLS` have a type for each side: `0x10` stops a fighter, `0x12` is
  a wall to be slammed into, `0x14` a danger wall. DOA2U's danger bounce carries a
  fighter two meters out through the wall and throws them back; in DOA4 they stay
  at it, so `CP` and `RAY` have `danger_slam`: an ordinary slam with the extra damage, at any angle and distance
  (DOA4 `0x824e6498`; DOA2U asks `0x00101b10` for that and `0x00101b80` for its bounce). Life (`0x82c54ec4`,
  `0x0069262c`: 240) and the extra damage (`0x82c2a6a8`, `0x006a8020`: 10, for a throw 0.1601 of its damage and 4 more)
  are the same in both games. `danger_throws` is for walls that change a throw into them, DOA4's types `0x22`, `0x23`, `0x26`
  and `0x27` (`0x824e9920`), not `0x25`: `CP`'s, not `RAY`'s. `RAY` and `NY`
  take them from DOA4's collision files (`S*_DAT.BIN`), and `CP` and `TS2` are converted from theirs whole, as Seaside
  Market is, so that the walls go around the median (section 1.3 B) and the pillars. `AQU`, `POL` and `KYR` have no collision in DOA4: their bind hook
  (`+0x3c`) is the common `0x82546ca8`, which sets no triangles and no walls, and their files belong to other arenas.
  So their walls are measured from what is drawn. The Dojo's
  screens and Seaside Market's stalls break, and the market has ledges to fall from (section 4.1); others
  stay solid. The outer walls of the rooms in `effects.room` use the next type up
  (`0x11`, `0x13`), which does the same to a fighter and holds the camera too.
  The Dojo's screens and posts let it through, or it jams between them and a wall.

### 4.1 Stage materials, light and scripts

DOA4 surfaces have up to three textures and their own lights. DOA2U's
fixed-function path cannot draw them, so the converter marks such a block and the
presenters draw it with a shader of its own (`stageMaterialSource` in
`recomp-runtime/d3d_draw_shader.cpp`).

**In the file** (`recomp-runtime/stage_material.h`). Bit `0x10000` of a block's
lighting word (`+0x68`) marks a stage material. The second dword of each 16-byte
texture record (`+0x74`, `+0x84`, ...), which the game does not read, holds:

| Record | Bits | Meaning |
| --- | --- | --- |
| first | 0 | lit; else vertex colors only |
| first | 1 | the texture darkens the highlight too |
| first | 2 | additive: destination factor `ONE`, black fog |
| first | 3 | no fog (DOA4 fog switch at `+0x34` is `0`; skies need it) |
| first | 4 | mirror: shows the stage's mirror image instead of the first texture |
| first | 5 | projector: additive dual-spotlight projection reading `recomp_stage_scenery.projectors` |
| first | 6 | rain curtain (`0x821822f0`): `tex0` alpha mask, `tex1` mist scrolling U (`+0.001`/update + station phase), `tex2` rain streaks scrolling V (`-0.05`/update) |
| first | 7 | sea (`0x8216fcf0`): a reflection that signed normal maps (`V8U8`, role `5`) bend, and a highlight. The reflection is the mirror image with bit 4, else the first texture by the pixel's place on the screen |
| first | 8..11 | secondary scenery rig index (`1..15`, `0` = primary scenery); applies to deferred blended blocks too |
| first | 12 | wet sand (built at `0x8244dab8`): the one layer multiplies the first texture and, by its alpha, adds the mirror image first |
| first | 13 | shore foam: its `ANIM0` sequence fades out from the 76th image on |
| first | 16..31 | signed `int16_t` updates in which the texture runs once along U, or 0; on the sea, updates between waves, or 0 for none |
| later | 0..3 | role: 1 layer, 2 highlight mask, 3 environment (sphere map), 4 normal map, 5 ripple (bends a mirror image, two updates each, or three on the sea), 6 opacity (floor opacity; UV set stored in place of the normals), 7 `ANIM0` (animated sequence replacing slot 0), 8 `ANIM1` (animated sequence bound into layer slot 1) |
| later | 4..7 | a layer's (`1` or `8`) DOA4 mode plus one: 0 blend, 1 add, 2 subtract, 4 overlay, 5 screen, 6 multiply |
| later | 8 | uses the second UV set |
| later | 16..31 | signed `int16_t` layer U-scroll period (role `1`), or 8-bit frame `step` + 8-bit `phase` offset (roles `7`/`8`) |

**At run time.** `game_render_state.c` binds only the first texture of a marked
block and gives the block's address to the draw adapter while the chunk is drawn.
`d3d8_draw_adapter.c` reads the other textures from the block. Each stage update
publishes `lighting.scenery` in `recomp_stage_scenery`. Ambient light goes from
`ground` to `sky` with the normal's height. Up to four lights add diffuse light and
a Phong highlight per pixel. Fog goes from nothing at `near` to `amount` at
`middle` and to full at `far`, and its color from `middle_color` to `far_color`.
A stage has a highlight mask, environment or normal map only where the DOA4 shader
number does (`SPECULAR_SHADERS`, `LAST_TEXTURE_ROLE` in the converter). A floor
with an opacity map (shader 35) stores that map's UV set in place of the vertex
normals, since a mesh has only two UV sets and the floor faces up.

**Light values.** `DOA4_LIGHTING` in the converter has each stage's scenery lights,
fighter lights and fog, measured in the light and fog tables of DOA4's executable,
and `lighting.glow` for `CP`, `POL`, `TS2` and `RAY` (`NY` and `KYR` have none).
DOA4 lights the fighters apart from the scenery, and so does the conversion: a stage
with `scenery` lights also gives its `lights` to the fighters' own light table
(`0x00116c30`, else the unused ID's row at `0x006cf4b8`). They are half as bright as
DOA4's, whose materials take half of a light. A stage that is not measured gets a
default daylight. `AQU` is a black void with one lamp over the fight and black fog
from 10 m to 30 m.

DOA4's fog covers the fighters too. DOA2U has one linear ramp for them, so
`lighting.fog` takes the slope of DOA4's ramp from `near` to `middle`, and the color
it has 5 m from the camera. It misses the change of color with distance.

**Shadows.** `shadow_intensity` is measured in frames of DOA4 for each stage
(`DOA4_STAGE_META`), except `RAY`, which has the default `0.25`. The Opera House has no
visible fighter shadow, so it has `0`. DOA4's shadows have a softer edge than DOA2U's.

**Wet road and glow** (`recomp-runtime/custom_stage_screen.c`). On Casino Street,
DOA4 draws the half-transparent street (shader 35) over an opaque water sheet
5 to 9 cm below it (object `0x183`), marked with flag `16` and 24 ripple
textures (`122..145`, role `5`, two updates each). A stage with a `"scene":
false` flipbook runs a mirror pass before drawing the stage through the game's
floor mirror (`0x00279b60`, `0x00279d60`, `0x0027a430`, `0x0027a690`), drawing
only what DOA4 puts in it: mirror-only objects (`0x15F`, `0x17B`), mirror
variants of a changing sign (`0x104`/`0x107`/`0x10A`), the other changing signs,
the median sign's message (`0x160`) and the cars. The shader projects each water
pixel into that image and bends its coordinates with the active ripple texture.
The image is taken in the game's own plane, or in the one at `effects.mirror_y`
(`0x0027a070`).
`lighting.glow` runs through the game's bloom at frame hook `5` (`0x0025ef80`,
per-slot bloom at `0x007ae308`): each channel at or over its `threshold`
spills `channel * gain`, blurred with deviation `radius` (in 120ths of the screen's
width) and added over the frame. The values are DOA4's (request `0x824470d8`, bright
pass `0x82447390`, additive composite `0x82447640`). It blurs in 11 (`POL`), 5 (`TS2`),
3 (`CP`) and 1 (`RAY`) passes; one pass of the combined deviation differs by at most
5 of 255 levels, so ours has one.

DOA4 filters the finished frame, so its fighters glow a little as well. Ours do not,
which is a choice: DOA2U's white cloth has a blue tint (its material takes 1.3 of blue
light and 1.1 of red and green; DOA4's takes the same of each), so blue alone passes the
threshold and the cloth gets a violet halo. On `POL` and `TS2`, whose thresholds are
below lit white cloth and skin, fighters would burn out. While the stage is drawn, the
back buffer's alpha is a mask: stage surfaces write 1 and everything else 0
(`submit_glow_masked` in `d3d8_adapter.c`), so a sign does not glow through a fighter in
front of it either. Blended draws, such as hair tips, leave the mask as it is.

The white plaster along Seaside Market's stairs is over the glow's threshold too. DOA2U's
fall camera looks down on it, where it burnt out, so the converter draws it at 0.85 of
its brightness (`DIMMED`), which is a choice.

**Depth of field and color levels.** These stages use neither. Depth of field
(`0x8243f828`) needs `0x82c3d380`, which a fight clears (`0x8250dd30`) and only one
other stage (`0x825fef00`) and the opcode `80` of cinematic scripts (`0x823713e0`) set,
or `0x8319260c`, set in a state that is not identified. No versus intro or win pose was
found to start such a script, which is not proof that none does. Only stage `12` asks
for color levels (`0x82577b38`).

**Casino scripts.** DOA4's stage code draws some objects in turn (tables at
`0x825b3968` and `0x825a5430`). They become `effects.flipbooks`; the median sign's
message scrolls. The cars (`0x825a9c18`) become `effects.traffic`: four each of
four kinds on four lanes, with the writing on their doors (`0x15a`, `0x181`). Falling rain and mist curtains (`0x151` cylinder and
`0x152` sheet, `0x825b92c8`/`0x825b9508`/`0x825b9b00`) become `effects.rain`
with flag `64` (`STAGE_MATERIAL_RAIN`).

**Casino's median.** The arena is DOA4's whole road (`SCP_DAT.BIN`, chunk 0): two
lanes with a two-sided median between them, open at the crosswalk and at both
ends. The game looks for a wall only over a floor cell of zone `0xf`
(`0x146a60`), so the median's cells have it (`solids` in `tools/doa4_collision.py`).
Its two railings (type `0x22`) and the neon sign (`0x27`) are the rails of `effects.vault`:

- **Knocked over.** DOA4 answers those types with row 10 of its wall moves
  (`0x825b5d38`, `0x821b57d8`) for a launch or a throw aimed at the wall
  (`0x824e46a0`); a glancing hit slides along it. DOA2U has the same row
  (`0x440e88`, moves `0x275..0x278`) but asks for it only at a rail that is a
  stage object. The runtime asks for it here too. The wall's damage is DOA2U's own, and
  the sign's is that of a danger wall. A throw goes over if it is one of those made for a danger wall
  (`0x106050`, table `0x6ac3c8`), at the railings too as in DOA4 (`0x824e9920`). DOA4's table (`anime_cm.bin`)
  keeps some throws on their side; its throws are others, so here all of them go over.
- **Vault.** DOA4 `0x824e5408`: a dash (move 3) within 0.7 m or a run (move 5)
  within 1.5 m, at most 60 degrees off straight, while the opponent does not
  vault. The computer's fighters do it by the same rule. DOA2U has no such move, so
  `tools/doa4_vault.py` puts each fighter's two motions (`0xd6`, `0xd9`) and scripts
  behind the collision data, without the voices. They run as DOA2U's step `0xc2`,
  whose script and motion the runtime replaces.

All that stands in a rail, as the sign's board, message and lamp post, hides together when the rail, from the
floor to 2 m, is between the camera and a fighter's middle.

**Spectators and animals.** Of the seven converted stages, three populate
animated rigid-bone characters or animals during a fight (all rigid per-bone
meshes evaluated via `0x825625a0` / `0x82564770` using `Rx * Ry * Rz` Euler
angles from `S<CODE>_DAT.BIN`, with no GPU skinning). They play DOA4's clips at
run time (`effects.actors`). Clips under 300 frames keep each frame, since a
monkey's limb turns up to 48 degrees in one, and longer ones every second. Those
who stand still are left out within 3.5 m of the camera: a replay can start right
behind one.

- **`CP` (Casino Street):** 30 human spectators across 7 rigs (`Obj 0..104`, 15
  bones each; table `0x82bd01c0`, init `0x825b8258`, behavior→anim `0x825b6040`,
  animations `SCP_DAT.BIN[2..21]`). `CP[0..27]` are converted, without the 2
  distant off-street block walkers `CP[28..29]` on `0x82bd0ae0`. As in DOA4 they
  are not in the mirror image. DOA4 starts a next clip when one ends, by chance
  from a behavior's few; the conversion plays them in turn. The people by the
  street do not cheer at a hit (`0x825b6228`).
- **`RAY` (The Crash Club):** 53 club-goers across 7 rigs (`Obj 0..104`, 15 bones
  each; groups `0x82ecbfe8`, standing tables `0x82bb81c0..0x82bb8410`, walking
  loops `0x8350e8d0`/`0x8350ec70`/`0x8350f110`, anim lists `0x82ecbfb0`, init
  `0x826884b8`, animations `SRAY_DAT.BIN[2..6]`): 38 standing and 15 walking
  around the circular galleries (`spin`). DOA4 blends a standing one back to the
  start of the same clip every 300 to 599 updates (`0x826880d8`); here it loops.
- **`TS2` (Temple Hall):** 20 Japanese macaques sharing one 16-bone rig
  (`Obj 0..15`, `tex 105`; animations `STS2_DAT.BIN[3..42]`). The 16 at
  `0x82f3cb30..0x82f3cfe0` stay on their perch and play one clip over and over,
  a frame per update (`0x8270e3d0`, `0x82546f48`). The other 4 (`0x82f3d2b0`,
  `0x82f3d740`, `0x82f3ddb0`, `0x82f3e420`) jump down behind the ledge when a
  fighter comes within 1 m and climb back when both are 1.5 m away
  (`0x8270ec20`; the steps of the way at `0x8270ee98`): `effects.actors.hoppers`.
- **`POL`, `NY`, `KYR`, `AQU`:** None during a fight. All four `STAGE_*.TP` files
  have 0 multi-node `Hie` actor trees; `POL` (`0x82667c78`) draws 5 static
  objects and gates extra actors on `g_83023088 == 1` (Story cutscene); `KYR`
  (`0x82623070`) draws 34 static room objects with a no-op update (`0x82492830`);
  `AQU` (`0x8256c240`) draws 3 static objects and footstep dust only; `NY`
  (`0x82651510..0x8265df20`) makes zero calls to the skeleton/actor runtime and
  `SNY_DAT.BIN` holds only collision, one XVP, and cloth curtains.

**The Crash Club (`RAY`) scripts.** Stage ID `36` (vtable `0x8228cf18`).
`lighting.scenery.keyframes` cycles DOA4's three mood records (`0x82bb6a28`, `0x82bb6b10`, `0x82bb6bf8`; `0x82685bf8`, `0x82685938`)
over 2760 updates (`A` 420 -> `B` 720 -> `A` 420 -> `C` 720 with 120-update linear
blends) while the two opposing directional siren lights spin (`-0x100` pitch, `+0x100`
yaw per update) and fighter light 3 (`0x82bb718c`, `0x82685720`) orbits in a 5 m circle
every 240 updates. `lighting.scenery.rigs[0]` drives the pulsing ambient neon rig
(`0x82bb7bd0`, `0x82687680`) for the 28 objects in `0x82bb7cb8`. `effects.projectors`
projects two animated dancing-silhouette spotlights (`0x82689548..0x8268a3c0`, shader
`0x824602f8`, textures `72..296`) additively onto room shell object `146`. Animated
textures (`0x82bb79c8`, `0x826866d0`) cycle on floor `170`, wall screens `145`/`147`,
and barrier panels `180..191`; `145`, `147`, and glass pillars `205..213` scroll along
U (`0x82686268`); and overhead structures `193`, `203`, `153`, and `141` spin at
`±0.1°`/update (`0x826866d0`). The floor hurts a fighter slammed on it within 3.6 m of the middle (`0x82685258`,
`0x822a9f98`; areas' `danger_floor`): a script's event 1 costs 0.1601 of the damage and 4 more, event 4 costs 10
(`0x82c2a6b8`). DOA2U has the same events on its stages `0x37` and `0x18` (`0x00107b60`) at twice the price
(`0x006a8030`), so `custom_stages.c` changes the price on this stage. Such a slam also puts the neon rig out: it flickers back
over 45 updates (`0x82bb7d28`, `rigs[0].pulse`). The stage hums all the time (sounds 460 and 461, `ambience`), 7 dB
quieter than in DOA4: about -54 dB(A) in the mix, where the backgrounds of 17 DOA2U stages measure -39 to -60 (median -46).

**Kyoto Room (`KYR`) scripts.** Stage ID `41` (vtable `0x8228b318`): init
`0x82622f18`, pre-draw `0x82623068` (`0x826230e0` shadow map), draw `0x82623070`;
update and round reset are no-ops (`0x82492830`). All 34 objects (`0..33`,
`0x82bc2930`) are static scenery with fighter shadow receiving on floor `obj 19`
(`converted`). No moving or breakable props, loose objects, particles, dynamic
lights, or stage transitions exist in DOA4's code.

**Opera House (`POL`) scripts.** Stage ID `28` (vtable `0x8228cb98`): init
`0x82667c40` (`0x82667d58` static objects, `0x826685e0` cutscene objects), draw
`0x82667c78`, focus/DOF `0x82667e28`; update, reset, and pre-draw are no-ops.
- Static hall, gallery, statues, chandelier, and backdrop (`obj 10..14`,
  `0x82bbb500`), including baked upside-down geometry below `y = 0` viewed
  through `obj 13`'s shader-35 marble floor (`sub 108, 110, 111`, opacity `tex 25`):
  opaque geometry and `obj 11`'s blended mirrored chandelier crystals and
  additive candle glows below `y = 0` (`sub 4, 6, 7, 11, 12`) are `converted`
  (split into list `1` ahead of the floor so the floor does not depth-cull them).
  DOA4 runs no planar mirror pass (`0x8245e1b0`) and draws no mirrored fighters
  on `POL`.
- Screen bloom (`0x824470d8`, `g_834cda90`, `g_82bbb528`): `converted` via
  `lighting.glow`.
- Loose cutscene overlays `obj 0..9` (`0x8216f2e8`, `0x826686a8`) and `obj 15`
  (`0x82667fb0`/`0x826680f8`): drawn only during story cutscene `0x41`
  (`g_83023088 == 1 && g_8302308e == 0x41`), not in an ordinary fight (`not converted`).

**Tatami (`AQU`) scripts.** Stage ID `23` (vtable `0x82289120`): init
`0x8256bfe8`, reset `0x8256c160`, update `0x8256c240`, draw `0x8256c278`, pool
alloc `0x8256c348`, shadow pass `0x8256c9b8`.
- Endless `8 m` tatami mat grid (`0x8256c450`, table `0x82c16e18 = [2, 1]`):
  tiles `[-128, +128] m` around the camera with detailed `obj 2` inside `50 m`
  (`dist^2 < 2500`, 121 placements) and flat LOD `obj 1` beyond `50 m` (968
  batched outer tiles) (`converted`).
- Sky dome `obj 0` (`0x8256c888`) translated to `(camera.x, 0, camera.z)`:
  left out, since DOA4's black fog hides all of it.
- Light 0 is put over the middle of the fight at each round reset (`0x8256c160`).
  The conversion keeps it over the origin, where each round starts.
- Fighter floor-dust particles (`0x826e3930`/`0x82706050` init, 300-particle
  pool in `0x8256c348`, `0x827061d0`/`0x82706e70` update, `0x8256caf0` draw;
  scale `0.35`, tint `255, 235, 210` at `0x82ba5ef0`/`0x82ba5ff8`): `converted`
  via `effects.particles` with a tinted procedural puff billboard.

**Temple Hall (`TS2`) scripts.** Stage ID `30` (vtable `0x8228e500`): init
`0x826e5860`, reset `0x826e5bc8`, update `0x826e5e80`, draw `0x826e60f8`, pool
alloc `0x826e6200`, shadow pass `0x826e7ee8`, round reset `0x826e6388`, hit
event `0x826e6790` (`0x826e6b30`), DOF `0x826eee50`.
- Static scenery (`0x82ba6bd0`, 48 objects, `0x826e7d60`) plus two extra placed
  copies of `obj 125` (`0x82f2c3b0`/`0x82f2c400` at `(±3.5..3.6, 9.85, -1.15)`
  yaw `±24°`, scale `(1.02, 1.21, 1.0)`): `converted`.
- Seven altar smoke/incense plumes (`0x82f3c680` `smoke[0..6]`, `0x826ee298`/
  `0x826ee388`; `smoke[7]` is zero-positioned in DOA4): loose 40-frame flipbook
  `obj 16..55` (`0x82161668`) above the altar at `z ≈ -8.6..-8.8, y ≈ 2.8..3.0`:
  `converted` via `effects.flipbooks`.
- Four flickering altar candles (`0x82f3c570`, `0x826eccc8`/`0x826ecf00`/
  `0x826ecfd0`): loose `obj 205` body, `obj 208` flame, and additive `obj 209`
  halo at `(±2.288, 1.79, -7.301)` and `(±1.733, 1.64, -7.41)`: `converted`.
- Five swinging ceiling chandeliers (`0x83548c90`, ctor `0x82b34e08 ->
  0x826e9f40`, `0x826ea7b0`/`0x826ea060`/`0x826ea198`): loose body `obj 60`,
  5 m chain `obj 131`, finial `obj 132`, and additive glow `obj 133`
  (`0x82f3aa50`, `0x826eb770`/`0x826eb880`) pivoted from ceiling hook
  `y = 9.2303` at `(-4, *, 1)`, `(0, *, 1)`, `(4, *, 1)`, `(-1.8, *, -3.5)`,
  `(1.8, *, -3.5)`: `converted` via `effects.flipbooks` wobble.
- Eight hanging temple banners (`0x82f3b020`, `0x826ec020`/`0x826ebc38`/
  `0x826ebf40`): loose shared mounts `obj 158, 159, 160` and panels
  `obj 157, 165, 170, 175, 180, 185, 190, 195` pivoted from ceiling rod
  `y = 9.2209` at `z = -8.3..-2.9` (`converted` via `effects.flipbooks`
  wobble); the 32 multi-cloth streamer strips (`obj 161..164, ..., 196..199`,
  `g_83188cc0`, `0x826ecbb0`) are `not converted`.
- Two large swinging side gongs/bells (`0x82f34f20`, `0x826e8860`/`0x826e8450`/
  `0x826e8780`, hit trigger `0x826e6790 -> 0x826e6b30`): loose frames `obj 114,
  128, 129, 130` and swinging gong assemblies `obj 124, 126, 127` pivoted at
  local `(0, 2.2734, 0.0242)` at `(-6.397, 0, 1.81)` yaw `-70°` and `(6.355, 0,
  2.015)` yaw `+70°`: `converted` via `effects.props` (`swing`, with per-wall
  `fade_model`).
- Fighter floor-dust particles (`0x826e3930`/`0x82706050`, scale `0.70`, tint
  `205, 190, 170`): `converted` via `effects.particles`. View-faded light shaft
  `obj 57` (`0x82f3c5f0`, `0x826edee0`: kept as static, view fade `not converted`),
  ambient dust sprite `obj 59` (`not converted`), and 20 rigged animated monkeys
  (`0x82ba7158`, `obj 0..15` `HIE_TREE`, `0x826ee890`/`0x826ee9e0`/`0x826eec10`,
  `converted`, see above).
- Stage-transition breakables (upper-tier drop): the four intact wooden
  upper-balcony panels (`0x82f34740`, `obj 210..213` at `y = 11.1835,
  z = 4.3344`, yaw `180°`) are placed statically (`converted`). Nobody fights up there: Temple Hall is the lower
  half of a pair (`0x82c49ddc`: `0x10` above, `0x1e` below, `-2` = nothing under it), so the panels are
  the way in for a fall from stage `0x10` (`TS`). `0x826e6960` breaks them once; what sets its flag was not found.
  Converting that needs `TS` as the `partner` above. The drop, shatter frames (`obj 62, 70, 90`, `obj 214..217`), and 42
  debris pieces (`0x82ba6f48`: `obj 63..68, 71..88, 91..108`) are `not converted`.

**Dojo (`NY`) scripts.** Stage ID `15` (vtable `0x8228c868`): init `0x826515a8`,
reset `0x82651970`, update `0x82651bd8` + `0x82652310`, pre-draw `0x826522c0`
(shadow `0x82653710`, mirror/water `0x82653a48`), draw `0x82651ce8`, pool alloc
`0x826512c0`, shoji collision `0x8265ffc0`, hit callbacks `0x82652900`,
`0x82652ca0`, `0x82652d10`.
- Indoor wooden floor planar mirror (`0x82653a48`/`0x82653d38`, `0x8245e1b0`):
  moves mirror-only room `obj 82` into a `"scene": false` flipbook (enabling
  `custom_stage_screen.c`'s mirror pass) and draws an opaque mirror sheet 5 mm
  below `obj 287, 288` with wood planks `tex 695` alpha-blended in list `1`
  over it (`converted`; fighter reflections remain out, as on Casino).
- Eleven loose hanging ceiling lanterns (`0x82ebcad0[0]`: `obj 194`, positions
  `0x834c7570`: 6 inside the arena, 5 down the corridor) and 20 loose additive
  lantern glow sprites (`0x82ebcad0[1]`: `obj 192` as crossed double-sided
  quads, positions `0x834c7810`: 11 inside ceiling lanterns, 9 on porch/
  corridor): `converted` via `effects.flipbooks`.
- Nine loose hanging bamboo blinds (`obj 109, 112, 115, 119, 122, 125, 128,
  131, 134`) and 18 swinging tassels (`obj 110, 111, ..., 135, 136`, ctor
  `0x82a9b8b0 -> 0x82657c20`, cloth attachment `0x834c76d0`, `0x8265a3c8`/
  `0x8265a520`/`0x8265b500`) along the East, North, and West arena walls:
  `converted` via `effects.flipbooks` wobble.
- Twenty-four breakable shoji/fusuma panels (`0x834be7e0`, `0x8265efd0`/
  `0x8265f1a8`/`0x8265fbf8`/`0x8265ffc0`, positions `0x834c73f0`, panels
  `0x82bbe530`: `14..44, 84..101`, paired low-poly proxies `0x82bbe590`:
  `15..45, 86..102`, SFX `141/142` and `138/139`): `converted` via
  `effects.props` (`break` with `walls`). They stand in 13 walls. Each is a box
  in `collision.bin`: it stops a fighter who walks or runs, as in DOA4, and falls away from one who is
  knocked into it, which opens the way until the next round. The box is 0.5 m thick, not DOA4's 0.14 m:
  DOA2U pushes a fighter out by the nearest side, and a runner covers 0.13 m in an update.
  `0x8265ffc0` only adds the floor of a fallen screen. Both screens of a
  wall fall together, and an unbroken wall hides while it is between the camera and
  a fighter. `obj 47..54, 85, 90, 95, 103..105` hold the same screens as unbroken
  pairs, so they are left out. The speed and angle of the fall are chosen, and
  the sounds are `not converted`.
- The corridor (`z` 2 to 18) and the gallery beside it are open to the fight, with
  floors and walls from `SNY_DAT.BIN`.
- Five swinging corridor hanging lamps (`0x834c24f0`, chains `obj 184..188` and
  shade `obj 189`, `0x82656dd8`/`0x826573a8`) and seven animated candle/lamp
  flames (`0x834c71f0`, loose `obj 190` cycling 16 sampled frames of
  `0x82bbdef0`: `tex 248..281`, `0x82655170`/`0x82655290`/`0x82655368`/
  `0x826573a8`, with the last two drawn in the mirror pass too): `converted`
  via `effects.flipbooks`.
- Four oscillating directional lights (`0x82bbde90` -> `0x82bbdd94`, 180-update
  period, `±1024` yaw in `0x82654f58`): `converted` via
  `lighting.scenery.light_sway`.
- Side gate/shrine `obj 183` (`0x82ebcef0` at `(3.973, 0.1, -5.608)`,
  `0x8265b7f8`): placed statically, turned as DOA4 has it (`0x82ebcf08`) (`converted`; it rocks when it is hit,
  `0x8265b6e0`: `not converted`).
- Camera: 67 volumes of `SNY_DAT.BIN` tie to the Dojo's objects (`0x826540b8`, `0x82bbd6b8`), as in Seaside
  Market. What stands between the camera and a fighter fades by them, the lintels, the corridor's posts and the
  veranda's railing (`0x82bbdc48`) to 0.2 (`0x82177bcc`): `converted` via `effects.fade`. They fade in 4
  updates, not in DOA4's 10, as DOA2U's camera turns faster.
- Fighter floor-dust particles (`0x82654de0`/`0x82706050`, scale `0.35`, tint
  `255, 235, 210`): `converted` via `effects.particles`.
- The veranda (area 1, `g_82fb8fa7 == 1`), a roofed porch above the garden: `converted`. A hard hit into the
  revolving wall on the north porch (`0x82ebcf20` at `(2.0, 1.495, -8.0)`, trigger `0x8265c478`) takes the fighter
  through, and the other one follows. The wall makes half a turn in a second (`0x8265be50`, angles `0x82bbe2f0`), and shows
  its objects 0 inside and 1 outside (`0x8265c940`), with its sound (140, `0x82e68210`; `sounds.json`). It works both ways, and the next round starts where the
  last one ended. A softer hit slams the fighter, and a walk stops at it. The veranda draws the
  objects of `0x82bbd1e8`, `0x82bbd174` and `0x82bbd3c4` (`area_models`), and lights the fighters by `0x82bbd500`
  (`0x826512b0`, `fighter_lights`). The height that the camera keeps to (2.6 m) is chosen. The pond behind the
  garden (`obj 71`, `0x82653d38`) is `SEAS`' sea with numbers of its own (`0x8243eac8`), and mirrors the sky
  and the hills (`0x82bbd3e4`) in the plane `y = -10.34`.
- `Not converted` there: the way down through the railing to the garden (`NY2`, row 4 of `0x82c2a368`), a stage
  of its own for which no ID is free, so the gap in the railing is a wall; the 11 swaying pieces at `0x82ebcb30`, 34 m off
  (`0x82655c08`/`0x82655f58`/`0x82656480`), whose drawing was not read; and the fog, which starts 10 m farther off (`0x82bbd5e8`).

**Seaside Market (`MK`, `MK2`) scripts.** Stage IDs `14` and `22` (vtables
`0x8228b818`, `0x8228c390`; partner table `0x82c49ddc`). One set of coordinates
holds both, so no fall shifts anything (`0x82c2a3e0`).
- Four levels: the street (area 0), the stairs below the open ledge (area 1), the
  beach (area 2, 4, 5) and the awning under the three railings (area 3): `converted`.
  A fighter knocked over the ledge tumbles down the stairs to the beach, kept on them by the area's `lane` (the follower
  waits on the street until the beach binds). One knocked over a railing comes down in the middle of the awning
  (`z = -17`, the landing spot in `0x82645e90`, whose only known call DOA4 never reaches; a straight fall would go
  through the stone bank above the awning), bounces 1.3 m up as DOA4's do
  (`0x824ea228`, moves `0x439` to `0x43c`, 20 non-lethal damage) and falls in one arc onto the sand, beside the palms and
  loungers (`posts`). A ledge throw starts only at the open ledge (wall type `0x21`; the railings are `0x16`, `0x10bec0`): the thrown body
  falls and the thrower jumps after it. The street's grid goes on 2.5 m past the railings (`spare`), as the game holds
  that body at the floor's height until its own fall starts. The fight goes on there, and so
  does the next round.
  DOA4's next areas are at `0x82633148` and `0x82661028`, its walls' types as in
  `tools/doa4_collision.py`. DOA4 sends a body past `z = -13` to the beach at once. Ours all land on the stairs: DOA2U's
  fly that far before they sink below the street, and were moved 9 m on when they did.
- The stairs' floor goes on beside the stairs and past their end, down to where the fall goes on: DOA2U's
  bodies roll wide of DOA4's. Beside the stairs it goes up to the ground that is seen there, up to 1.5 m higher.
- Five fight starts (`0x82c55770`): `converted` via `starts`.
- Carts, pennants, flags, palms (a trunk and 18 to 21 fronds each), loungers: placed
  by code in DOA4, baked where they stand (`converted`). Palms sway as `flipbooks` (`_FadeGroup.sway`), each as one
  piece, and each of the 64 pennants on the four ropes swings on its own (`_pennant_books`).
- The 4 large flags of the street and the 14 of the beach are cloth in the wind (`0x82346f78`, wind `0x82e73e98`):
  `converted` as 60 poses of a loop of 12 s that `blend_into` goes between. `tools/doa4_flags.py` makes them with a
  small cloth of its own, fitted to DOA4's solver: over 6 to 8 s its points are 6 to 23 cm from DOA4's on average, on
  flags whose points move 18 to 115 cm. The beach's flags share two cloths.
- Nine stalls, three carts, the barrels and the chicken baskets on the street, and a cart on the beach
  break (`0x8263fe98`, `0x8264eac0`): `converted` via `effects.props` (`shatter`, `BREAKABLES`). A stall's
  wall opens; the others' stay. The debris is DOA4's, all 267 parts of the largest stall, and starts at random
  places in its crates (`0x83490690`).
- Six vendors (`0x82bc2580`), and the eight chickens that the baskets let out (`0x826385a0`): `converted`
  via `effects.actors`, with DOA4's skeletons and motions. The vendors react to their stall's breaking.
  One within 3.5 m of the camera is left out, or their back would fill the picture.
  DOA4 leaves some of both out when characters 6, 10, 19 or 21 wear certain costumes: `0x82630088` sets a level from
  them, and the higher it is, the more the stage does not draw. That looks like a way to spare the Xbox 360 work, so
  it is left out here on purpose.
- Seagulls (`0x82bbf0e0`): `converted` via `effects.actors`, 50 to a flock (`0x82632050`).
- Balloons (`0x82637f70`, `0x8264cfc0`), which a hit cuts loose, and the palms' coconuts (`0x8264f468`):
  `converted` via `effects.loose`. A body that falls to the beach by the stairs cuts all 86 of the stand there, and
  none come back in the match: DOA4 does both. The tied ones lean on their strings as its solver has them (`0x826361e8`).
- The fence between the market and the café (wall id 9) only rattles (`0x8263fe98`), as in DOA4: nobody gets past it.
- Sounds: what breaks, falls and splashes, the fence and a door that a fighter is knocked into, the sea, gulls and
  awnings all the time, steps on the wet sand and in the sea: `converted` via `sounds.json` (`tools/doa4_stage_sounds.py`, which needs `ffmpeg`).
- Shore foam and wet sand (`0x82bbf1b0`, `0x82bbf3c0`): `converted` via `ANIMATED_TEXTURES`. From its 76th image
  on the foam loses 1/56 of its alpha per image, less up to 0.05 at random (`0x82646b20`).
- The sand at the water's edge (object 25, `0x8244d928`) adds 0.05 of the mirror image (`0x82647128`): `converted`.
- Splashes in the sea (`0x826ff788`, `0x826fe678`): a foot or knee that goes in throws up 25 particles, a foot that
  comes out drips, and the head, hips and hands of a body in flight throw up 50: `converted` via `effects.particles`.
  Our streaks do not lean along the movement. The ripples around the fighters are ours: no code of DOA4's was found
  that draws them there. The wet sand that DOA4's feet kick up (`0x826fd130`) is `not converted`.
- The sea (`0x8243ed40`, pixel shader `0x8216fcf0` and its copy `0x82172520`): `converted` via `SEAS`. 17 normal
  maps, three updates each, bend a reflection: a picture of the sky from the street, and on the beach the mirror
  image of six objects (`0x82bbf194`) in the plane `y = -17.5`. The mesh's vertex alpha lets it end at the shore.
  On the beach, waves 0.25 m high run in 12.5 m apart (`0x8216f900`).
- The fall camera follows a body past the awning too: a transition within one stage makes `0x3c8d0` start it
  anew, as a change of stage does. On the stairs its script does not end near the ground, as it does elsewhere,
  but when the body reaches the beach.
- Camera: what stands between it and a fighter fades by DOA4's own volumes, an XVP block of
  `S*_DAT.BIN`, one per group of objects (`FADE_GROUPS`): `converted` via `effects.fade`.
  Those of the palms are their trunks. A box around the leaves of the four by the stairs hides them too, on the
  street as on the beach, as DOA2U's fall camera comes down through them.
- The cafe tables behind the fence (walls `0x0c`, `0x21`, `0x22`) break in DOA4's code, but its walls keep every
  fighter from them, there and here.
- `Not converted`: the dry sand that feet press down (object 23, `0x82647d80`) and the water versions of two
  throws, Bayman's `0x1a2` and Leon's `0x1e1`: each needs a pair of motions that DOA2U does not have.

**Stage Select pictures.** `tools/convert_doa4_stage.py` extracts DOA4's own 4:3
and 16:9 Stage Select pictures from `spr.afs` (`spStgN.xpr` and `spStgW.xpr`,
Group 8 sprite defs at `0x82c5e5b8` and stage table at `0x82c22ac8`) for the
five selectable stages (`RAY`, `CP`, `NY`, `AQU`, `MK`), crops the `135×96`
opaque interior clear of DOA4's corner mask (and un-squeezes `spStgW` to
`180×96` square pixels), and writes `thumb_4x3.png` and `thumb_16x9.png` beside
`stage.json`. `TS2` and `KYR` are non-selectable sub-areas in DOA4, and
`POL` is not on its menu: none has Stage Select art on disc. Pass
`--thumbnail <image>` (or `--thumb-4x3` / `--thumb-16x9`) to supply captured pictures for them, or omit the flags to keep
`thumbnail_stage_id`.

**Car hits.** A car hits as in DOA4 (`0x825a81f0`, `0x824eb6b0`, `0x82500190`,
`0x824eb778`). Its box is 2 m wide and reaches 3 m either way from the front axle,
so it hits about 2 m before the bumper. It deals 30 damage of 240 life through the
game's own fields:

- From the front, or to a fighter who is down or in the air: thrown 5.3 m straight
  up, to land after 75 updates where they stood, as DOA4's motion `0x2af` does
  (move `0x194`, or `0x195` when hit in the back). DOA4 throws nobody along the street.
- From the side: a stagger on the feet, away from the car (moves `0x4a` to `0x4d`),
  as DOA4's `0x40da` and `0x40dc`.
- In the live frames of a hold: DOA4 plays the fighter's own move `0xd3`, a leap out
  of the way, without damage. Here it is DOA2U's own jump (move `0x30`), sent 1.6 m
  aside. No input ends it. A plain guard does not help.
- In a throw: both let go. The victim is thrown, and the thrower leaps aside without
  damage.
- While getting up, after a KO, or still reacting to a car: not hit. An opponent's
  blow in between ends that, and the next car hits again.

**Car lanes and sounds.** Within 50 m of the middle of the street, a car that has a
fighter at most 30 m ahead in its lane changes to the lane beside it (`0x825a7950`,
ways at `0x82bcebb0`), so it hits who steps in its way late, or stands in the lane it
changes to. It squeals as it turns, honks if a fighter is still near, and has DOA4's
engine, siren (the police car), passing and crash sounds (bank `68` of `snd.afs`,
`0x825a6f48`, `0x825a60f0`, `0x825a9620`).

**Known limits.**

- A mesh holds two UV sets, so a layer or mask that needs a third is left out
  (Tatami's mats, a Dojo window).
- Sign pictures cut where DOA4 crossfades them. The flame faces the arena, not
  the camera.
- Cars cast no shadows, and DOA4's 30-frame camera cut on a hit is left out, so a
  fighter thrown up leaves the picture for a moment. The
  stagger and the leap are DOA2U's nearest motions: the stagger goes 0.8 m where
  DOA4's go 2.6 and 3 m. Lanes meet half way between them, not at DOA4's `x` -4 and 4.
- A flip over Casino's median lands 4.7 to 4.8 m on with DOA2U's moves, and 3.9 to 4.2 m with DOA4's. The vault has
  no voice. A round starts where the converted stage always had it, as DOA4's own places for this
  stage were not found.
- Casino's rain curtains omit DOA4's 1/8-size HDR backbuffer-glow term (`0x821822f0`),
  and fighters do not appear in the mirror image (as in DOA4).
- Casino has no splash sprites, since none were found in DOA4: the stage's code
  (`0x825a2800..0x825be500`) never starts the water splash system (`0x826fdc40`),
  which six other places do, and names none of the file's ring quads
  (`0x6A..0x7E`). Raindrops show as the water sheet's ripple textures.
- The Crash Club's side halls, which show through the glass, lack two things. Object `173` is a faint ring of light: six
  columns of up to seven (`0x8350cdd0`, `0x82687828`) rise and fall like a sound meter every 90 to 150 updates, each ring
  1 to 2 times as wide at random. Object `204` is a serving robot: two of them turn (`0x82687c38`) as they glide along closed
  paths around those columns (`0x8350ef80`, `0x8350ea60`). No effect here fades models in a wave or moves one along a path.
- The Crash Club's wall burst (`0x8268c650`, `effects.wall_burst`) has DOA4's discs
  with their sizes and times (`0x82ecc788`), but the paths of the glass are chosen to look
  like DOA4's.
- Stage-transition areas (Temple Hall upper-balcony drop, the garden below the
  Dojo) and cutscene-only props (Opera House cutscene overlays) remain
  unconverted.
