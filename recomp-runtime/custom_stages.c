/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "custom_stages.h"
#include "custom_stage_bundle.h"
#include "custom_stage_effects.h"
#include "custom_stage_lighting.h"
#include "custom_stage_room.h"
#include "custom_stage_screen.h"
#include "dsound_buffer_adapter.h"
#include "host_time.h"
#include "kernel_abi.h"
#include "stage_material.h"
#include "xpr_header.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Guest state the hooks read and write (docs/stages.md, section 1). */
enum {
    STAGE_SLOT = 0x008783a9u,           /* g_stage_slot: the active slot, 0 or 1 */
    STAGE_IDS = 0x0087cfa4u,            /* g_stage_ids[2]: the stage in each slot */
    STAGE_AREA = 0x0087d570u,           /* the fight's area (tier) index */
    STAGE_AREA_LAST = 0x0087d571u,      /* and the one before it */
    STAGE_COLLISION_AREA = 0x00877c20u, /* the collision area 0x144660 maps it to */
    SLOT_BUFFERS = 0x0087d08cu,         /* per slot: +0 _dat.bin buffer, +4 .xpr buffer */
    SLOT_BUFFER_STRIDE = 20u,
    SLOT_LOADS = 0x008a3fecu,           /* per slot: state, device, wanted id, loaded id */
    XPR_BANKS = 0x00ea6888u,            /* g_stage_xpr_banks: one bank per slot */
    XPR_BANK_STRIDE = 0x4cu,
    XPR_BANK_MODELS = 0x34u,            /* the bank's model pointer array */
    XPR_BANK_MODEL_COUNT = 0x3cu,
    GROUND = 0x00e0d690u,               /* g_stage_ground: 7 floats, grid w, grid h, heightmap */
    GROUND_HEIGHTMAP_COPY = 0x00e0d6e8u,
    GROUND_SUBAREA = 0x00e0d658u,
    GROUND_WALL_COUNT = 0x00e0d65cu,
    GROUND_VERTICES = 0x00e0d660u,
    GROUND_SEGMENTS = 0x00e0d664u,
    GROUND_STATE = 0x00e0d64cu,
    GROUND_DATA = 0x00e0d708u,          /* per slot: its _dat.bin buffer, set by 0x144f70 */
    SHADOW_LEVEL = 0x006548f8u,         /* s32 the shadow pass reads */
    SHADOW_SCALE = 0x003c1de0u,         /* float 255 */
    STAGE_CTX_SLOT = 0x84u,             /* the stage context's slot byte */
    CAMERA_MATRIX = 0x00877eb0u,
    MATRIX_CURRENT = 0x00ea6080u,
    MATRIX_PUSH = 0x002840d0u,          /* fastcall: ECX a matrix to load, or 0 */
    MATRIX_POP = 0x00284140u,           /* fastcall: ECX the levels to pop */
    MATRIX_LOAD = 0x00283ea0u,          /* fastcall: ECX the matrix */
    MATRIX_TRANSLATE = 0x00283fc0u,     /* cdecl (x, y, z) */
    MODEL_DRAW = 0x00288aa0u,           /* fastcall: ECX the model */
    SFX_STAGE_KIND = 1u,                /* 0xd46f0's kind for a stage bank */
    LIGHT_DESC_STRIDE = 0x58u,          /* stage_light_table_load's 22-dword light descriptor */
    FOG = 0x00ea64a0u,                  /* g_fog: the 8 dwords fog_commit (0x286160) applies */
    FOG_MODE_SCENE = 0x0087ab48u,       /* stage_fog_update reads these three to pick */
    FOG_MODE_FLAG = 0x008a56b0u,        /* another fog than the stage's row */
    FOG_DEMO_FLAG = 0x00df493cu,
    CAMERA_OBJECTS = 0x00805f70u,
    CAMERA_EYE_WORK = 0xa8u,            /* in a camera object: its working eye, */
    CAMERA_TARGET_WORK = 0xb8u,         /* what that looks at, */
    CAMERA_FOV_WORK = 0xd8u,            /* the field of view, */
    CAMERA_WALLS_HOLD = 0xa91u,         /* and whether walls hold the eye */
    CAMERA_LAST_STAGE = 0x00806aa4u,    /* the stage that a camera object last saw */
    CAMERA_STRIDE = 0xce0u,
    CAMERA_COUNT = 5u,
    VIEW_MATRIX = 0x00879c10u,
    PROFILE = 0x0087cfa8u,               /* a pointer; */
    PROFILE_EFFECTS_VOLUME = 0x1bu,      /* u8: the S.E. Volume option in it, 0 to 100 */
    PAUSE_MENU_OPEN = 0x0087ae02u,
    FALLING_SIDE = 0x00df3bc4u,          /* u8: the fighter whose fall shifts the area */
    FIGHTER_POSITION = 0x0087ae34u,
    FIGHTER_STRIDE = 0x94u,
    FIGHTER_SETUP = 0x0087ae30u,         /* g_match_side_setup: a fighter's state, */
    FIGHTER_WALL_STATE = 0x44u,          /* in it: 4 for a hit on a danger wall, */
    FIGHTER_FALLS = 0x54u,               /* and 1 while they fall into another area */
    DANGER_FLAG = 0x00df3bf0u,           /* u8 per side */
    HIT_KEEPS = 0x00df3c60u,             /* u8 per side: the reaction to a fall has begun */
    BATTLE_PHASE = 0x00878394u,          /* 5 once a round is decided */
    FALL_SCRIPT_END = 0x006473dcu,       /* of the fall camera's default script: the kind of its end, */
    FALL_SCRIPT_END_Y = 0x006473e0u,     /* and for kind 2 the height that the body has to fall to */
};

/* The retail ids with no files, whose descriptors already point at the
   shared 0x25ee10 update: the five contiguous ones first. */
static const uint8_t CUSTOM_STAGE_IDS[CUSTOM_STAGE_MAX] = {66u, 67u, 68u, 69u, 70u, 4u, 6u, 22u};

/* The lifted originals each hook runs for a retail stage, and the two calls
   the loader makes: unload a slot's stage (0x149f90) and xpr_bank_load. */
extern void sub_00039390(void);
extern void sub_0003C8D0(void);
extern void sub_0004B4E0(void);
extern void sub_000D42C0(void);
extern void sub_000D46F0(void);
extern void sub_000C3DB0(void);
extern void sub_00100E50(void);
extern void sub_00101B10(void);
extern void sub_0010CE00(void);
extern void sub_0014B010(void);
extern void sub_00101B80(void);
extern void sub_000E00D0(void);
extern void sub_000E4F50(void);
extern void sub_00100F50(void);
extern void sub_00101440(void);
extern void sub_00106050(void);
extern void sub_00107550(void);
extern void sub_000E5AD0(void);
extern void sub_000E5B60(void);
extern void sub_00101D60(void);
extern void sub_00107B60(void);
extern void sub_0010BBA0(void);
extern void sub_00143B10(void);
extern void sub_001441B0(void);
extern void sub_00144660(void);
extern void sub_0014C430(void);
extern void sub_00116C30(void);
extern void sub_00118570(void);
extern void sub_00118C90(void);
extern void sub_00286160(void);
extern void sub_0025EE10(void);
extern void sub_0025EF80(void);
extern void sub_00149F90(void);
extern void sub_0028A080(void);
extern void sub_0026B300(void);

static CustomStage stages[CUSTOM_STAGE_MAX];
static uint32_t thumb_sprites[CUSTOM_STAGE_MAX][2];
static unsigned stage_count;
static uint64_t digest;
/* Whether the custom stage in each slot loaded; a failed load falls back to
   the retail path of its unused id. */
static bool slot_ready[2];
static unsigned drawn_frames; /* presented frames until the stage counts as no longer drawn */

enum {
    SLOT_WORK = 0x0087d094u,            /* per slot: its 256 KB work buffer (custom_stage_effects.c) */
    ROOM_CAMERAS_OFFSET = 0x3f000u,     /* a CustomRoomCamera for each camera, in guest RAM: a rollback rewinds them */
    ROOM_CAMERAS_SIZE = CAMERA_COUNT * sizeof(CustomRoomCamera),
    ROOM_WALL_MAX = 128u,
    AREA_MODELS_OFFSET = 0x3e000u,      /* the model table as one area shows it */
};
_Static_assert(AREA_MODELS_OFFSET + CUSTOM_MODEL_TABLE_MAX * 4u <= CUSTOM_VAULT_WORK_OFFSET, "the models overlap the vaults");
_Static_assert(CUSTOM_VAULT_WORK_OFFSET + sizeof(CustomVaultState) <= ROOM_CAMERAS_OFFSET, "the vaults overlap the cameras");

static uint32_t room_cameras(uint32_t slot)
{
    return *recomp_memory_u32(SLOT_WORK + slot * SLOT_BUFFER_STRIDE) + ROOM_CAMERAS_OFFSET;
}

/* ---- Registry -------------------------------------------------------------- */

unsigned recomp_custom_stages_install(const char *mods_root)
{
    recomp_custom_stages_shutdown();
    stage_count = custom_stage_scan_mods(mods_root, stages, CUSTOM_STAGE_IDS, &digest);
    return stage_count;
}

void recomp_custom_stages_shutdown(void)
{
    for (unsigned i = 0u; i < stage_count; ++i) free(stages[i].collision);
    memset(stages, 0, sizeof stages);
    memset(thumb_sprites, 0, sizeof thumb_sprites);
    stage_count = 0u;
    digest = 0u;
    slot_ready[0] = slot_ready[1] = false;
    custom_stage_sounds_unload();
}

unsigned recomp_custom_stages_count(void) { return stage_count; }
uint64_t recomp_custom_stages_digest(void) { return digest; }

static const CustomStage *find_stage(uint8_t id)
{
    for (unsigned i = 0u; i < stage_count; ++i)
        if (stages[i].id == id) return &stages[i];
    return NULL;
}

bool recomp_custom_stage_is_custom(uint8_t stage_id) { return find_stage(stage_id) != NULL; }

uint8_t recomp_custom_stage_id(unsigned index)
{
    return index < stage_count && !stages[index].lower ? stages[index].id : 0xffu;
}

/* g_stage_partner_ids (0x695978): the lower stage's id, -2 for a lower stage, -1 for one alone. The game loads the
   partner beside a stage and swaps the slots in a fall. */
void recomp_custom_stages_write_partners(void)
{
    enum { STAGE_PARTNERS = 0x00695978u };
    for (unsigned i = 0u; i < stage_count; ++i)
        *recomp_memory(STAGE_PARTNERS + stages[i].id, 1u) =
            stages[i].partner_id == 0u ? 0xffu : stages[i].lower ? 0xfeu : stages[i].partner_id;
}

const char *recomp_custom_stage_name(uint8_t stage_id)
{
    const CustomStage *s = find_stage(stage_id);
    return s != NULL ? s->name : NULL;
}

bool recomp_custom_stage_tag_allowed(uint8_t stage_id)
{
    const CustomStage *s = find_stage(stage_id);
    return s != NULL && s->tag_allowed;
}

uint8_t recomp_custom_stage_thumbnail(uint8_t stage_id)
{
    const CustomStage *s = find_stage(stage_id);
    return s != NULL ? s->thumbnail : 0xffu;
}

const char *recomp_custom_stage_thumb_path(uint8_t stage_id, bool widescreen)
{
    const CustomStage *s = find_stage(stage_id);
    if (s == NULL) return NULL;
    const char *path = widescreen ? s->thumb_16x9_path : s->thumb_4x3_path;
    return path[0] != '\0' ? path : NULL;
}

bool recomp_custom_stage_thumb_sprites(uint8_t stage_id, uint32_t *normal, uint32_t *wide)
{
    for (unsigned i = 0u; i < stage_count; ++i) {
        if (stages[i].id != stage_id) continue;
        if (thumb_sprites[i][0] == 0u || thumb_sprites[i][1] == 0u) return false;
        if (normal != NULL) *normal = thumb_sprites[i][0];
        if (wide != NULL) *wide = thumb_sprites[i][1];
        return true;
    }
    return false;
}

void recomp_custom_stage_set_thumb_sprites(uint8_t stage_id, uint32_t normal, uint32_t wide)
{
    for (unsigned i = 0u; i < stage_count; ++i) {
        if (stages[i].id != stage_id) continue;
        thumb_sprites[i][0] = normal;
        thumb_sprites[i][1] = wide;
        return;
    }
}

/* ---- Hooks ----------------------------------------------------------------- */

static uint8_t guest_byte(uint32_t address) { return *recomp_memory(address, 1u); }

static float guest_float(uint32_t address)
{
    float value;
    memcpy(&value, recomp_memory(address, sizeof value), sizeof value);
    return value;
}

static const CustomStage *slot_stage(uint32_t slot)
{
    return slot < 2u && slot_ready[slot] ? find_stage(guest_byte(STAGE_IDS + slot)) : NULL;
}

static const CustomStage *active_stage(void) { return slot_stage(guest_byte(STAGE_SLOT)); }

/* The header goes where the game reads a stage's .xpr, the data section to the
   slot's block above guest RAM.
   shortcut: frame snapshots leave that block out, as only drawing reads it. After a
   rewind to before a load, the slot's old stage draws with the new data until the
   load runs again; snapshot the block if that ever shows. */
static bool read_xpr(const CustomStage *s, uint32_t slot, uint32_t address)
{
    size_t size = 0u;
    uint8_t *xpr = custom_stage_read_xpr(s->xpr_path, &size);
    if (xpr == NULL) return false;
    const uint32_t header = custom_stage_le32(xpr + 8u), data = (uint32_t)size - header;
    const uint32_t block = XBOX_STAGE_DATA_BASE + slot * XBOX_STAGE_DATA_SLOT_SIZE;
    uint32_t first;
    xpr_turn_offsets(xpr, header, block - (address + header), &first);
    memcpy(recomp_memory(address, header), xpr, header);
    memcpy(recomp_memory(block, data), xpr + header, data);
    free(xpr);
    return true;
}

/* stage_slot_load_step (0xd42c0, cdecl (slot), true while loading). */
static void custom_stage_slot_load_step(void)
{
    const uint32_t slot = guest_byte(recomp_runtime.registers.esp + 4u);
    uint8_t *load = slot < 2u ? recomp_memory(SLOT_LOADS + slot * 4u, 4u) : NULL;
    const CustomStage *s = load != NULL && load[0] <= 2u ? find_stage(load[2]) : NULL;
    if (load != NULL && load[0] <= 2u && find_stage(load[3]) != NULL) custom_stage_screen_unload(slot);
    if (s == NULL) {
        sub_000D42C0();
        return;
    }
    if (load[3] != 0xffu) {
        const uint32_t args[2] = {load[3], slot};
        kernel_call_lifted(sub_00149F90, args, 2u);
    }
    load[3] = 0xffu;
    const uint32_t buffers = SLOT_BUFFERS + slot * SLOT_BUFFER_STRIDE;
    const uint32_t bin = *recomp_memory_u32(buffers), xpr = *recomp_memory_u32(buffers + 4u);
    bool ok = read_xpr(s, slot, xpr);
    *recomp_memory(STAGE_IDS + slot, 1u) = s->id;
    if (ok) {
        memcpy(recomp_memory(bin, s->collision_size), s->collision, s->collision_size);
        const uint32_t args[2] = {XPR_BANKS + slot * XPR_BANK_STRIDE, xpr};
        ok = kernel_call_lifted(sub_0028A080, args, 2u) != 0u;
    }
    if (!ok) fprintf(stderr, "recomp stages: stage %u (%s) did not load\n", (unsigned)s->id, s->name);
    else {
        custom_stage_lighting_reset(s, slot);
        custom_stage_effects_reset(s, slot);
        custom_stage_vault_reset(&s->effects.vault, s->id, slot, s->collision);
        if (s->effects.room) memset(recomp_memory(room_cameras(slot), ROOM_CAMERAS_SIZE), 0, ROOM_CAMERAS_SIZE);
        custom_stage_screen_load(s, slot);
        char folder[CUSTOM_PATH_SIZE];
        snprintf(folder, sizeof folder, "%s", s->xpr_path);
        folder[strlen(folder) - strlen("/stage.xpr")] = '\0';
        custom_stage_sounds_load(slot, &s->sounds, folder);
    }
    slot_ready[slot] = ok;
    load[0] = 0xffu;
    load[3] = s->id;
    kernel_return_caller_cleanup(0u);
}

/* 0x149f90 (cdecl (stage id, slot)): unload a slot's stage (also called by 0xd45e0 / 0xd4e50). */
static void custom_stage_unload(void)
{
    const uint32_t id = kernel_arg(1u), slot = kernel_arg(2u);
    if (slot < 2u && id < CUSTOM_RETAIL_STAGE_LIMIT && find_stage((uint8_t)id) != NULL) {
        custom_stage_screen_unload(slot);
        custom_stage_sounds_load(slot, NULL, NULL);
        slot_ready[slot] = false;
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_00149F90();
}

/* 0xd46f0 (cdecl (kind, id), u16 bank): borrow a retail stage's SFX bank. */
void recomp_custom_stages_sfx_bank_with_fallback(RecompFunction fallback)
{
    const uint32_t kind = kernel_arg(1u), id = kernel_arg(2u);
    const CustomStage *s = (kind & 0xffu) == SFX_STAGE_KIND && (id & 0xffffu) < 0x100u ? find_stage((uint8_t)id) : NULL;
    if (s == NULL) {
        if (fallback != NULL) fallback();
        else sub_000D46F0();
        return;
    }
    const uint32_t args[2] = {kind, (id & 0xffff0000u) | s->sfx_bank};
    kernel_return_caller_cleanup(kernel_call_lifted(sub_000D46F0, args, 2u));
}

static void custom_stage_sfx_bank(void)
{
    recomp_custom_stages_sfx_bank_with_fallback(NULL);
}

/* 0x143b10 (void): bind g_stage_ground and wall tables from the manifest. */
static void custom_stage_bind_ground(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL) {
        sub_00143B10();
        return;
    }
    const uint8_t index = guest_byte(STAGE_COLLISION_AREA);
    const CustomArea *a = &s->areas[index < s->area_count ? index : s->area_count - 1u];
    const uint32_t base = *recomp_memory_u32(GROUND_DATA + guest_byte(STAGE_SLOT) * 4u);
    const uint32_t sub = base + *recomp_memory_u32(base + a->subarea_index * 4u);
    const uint32_t heightmap = sub + *recomp_memory_u32(sub);
    const float ground[7] = {a->cell_size, a->height_scale, a->base_y, a->min_x, a->min_z, a->max_x, a->max_z};
    memcpy(recomp_memory(GROUND, sizeof ground), ground, sizeof ground);
    *recomp_memory_u32(GROUND + 0x1cu) = a->grid_w;
    *recomp_memory_u32(GROUND + 0x20u) = a->grid_h;
    *recomp_memory_u32(GROUND + 0x24u) = heightmap;
    *recomp_memory_u32(GROUND_HEIGHTMAP_COPY) = heightmap;
    *recomp_memory_u32(GROUND_SUBAREA) = sub;
    *recomp_memory_u32(GROUND_WALL_COUNT) = a->wall_count;
    *recomp_memory_u32(GROUND_VERTICES) = sub + *recomp_memory_u32(sub + 4u);
    *recomp_memory_u32(GROUND_SEGMENTS) = sub + *recomp_memory_u32(sub + 8u);
    *recomp_memory_u32(GROUND_STATE) = 0u;
    kernel_return_caller_cleanup(0u);
}

/* 0x144660 (void): map fight area index to collision sub-area index. */
static void custom_stage_collision_area(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL) {
        sub_00144660();
        return;
    }
    const uint8_t area = guest_byte(STAGE_AREA);
    *recomp_memory(STAGE_COLLISION_AREA, 1u) = (uint8_t)(area < s->area_count ? area : s->area_count - 1u);
    kernel_return_caller_cleanup(0u);
}

/* battle_find_spawn_set (0xc3db0, cdecl (stage id, variant)): where a fight can start. The game picks one at random.
   The set goes behind the stage's own collision data, in the slot's buffer. */
static void custom_stage_starts(void)
{
    for (uint32_t slot = 0u; slot < 2u; ++slot) {
        const CustomStage *s = slot_stage(slot);
        if (s == NULL || s->id != (uint8_t)kernel_arg(1u) || s->start_count == 0u) continue;
        const uint32_t offset = ((uint32_t)s->collision_size + 15u) & ~15u, size = s->start_count * sizeof(CustomStart);
        if (offset + 16u + size > CUSTOM_BIN_LIMIT) break;
        const uint32_t set = *recomp_memory_u32(SLOT_BUFFERS + slot * SLOT_BUFFER_STRIDE) + offset;
        const uint32_t head[2] = {s->id | 0xff00u | s->start_count << 16, set + 16u};
        memcpy(recomp_memory(set, sizeof head), head, sizeof head);
        memcpy(recomp_memory(set + 16u, size), s->starts, size);
        kernel_return_caller_cleanup(set);
        return;
    }
    sub_000C3DB0();
}

/* 0x1441b0 (cdecl (x, z, side), area): the area a fall from here leads to. */
static void custom_stage_next_area(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL) {
        sub_001441B0();
        return;
    }
    const uint32_t bits[2] = {kernel_arg(1u), kernel_arg(2u)};
    float at[2];
    memcpy(at, bits, sizeof at);
    uint8_t area = guest_byte(STAGE_AREA);
    const CustomArea *a = area < s->area_count ? &s->areas[area] : NULL;
    for (unsigned i = 0u; a != NULL && i < a->next_count; ++i) {
        if (at[0] < a->next[i].min_x || at[1] > a->next[i].max_z) continue;
        area = a->next[i].to;
        break;
    }
    kernel_return_caller_cleanup(area);
}

/* The model table without the models of the other areas: whatever draws passes over an empty entry. */
static uint32_t area_models(const CustomStage *s, uint32_t slot, uint32_t table, uint32_t count)
{
    const uint32_t shown = *recomp_memory_u32(SLOT_WORK + slot * SLOT_BUFFER_STRIDE) + AREA_MODELS_OFFSET;
    const uint8_t area = guest_byte(STAGE_AREA);
    for (uint32_t i = 0u; i < count; ++i) {
        const uint8_t only = i < CUSTOM_MODEL_TABLE_MAX ? s->model_areas[i] : 0u;
        if (i < CUSTOM_MODEL_TABLE_MAX)
            *recomp_memory_u32(shown + i * 4u) = only == 0u || only == area + 1u ? *recomp_memory_u32(table + i * 4u) : 0u;
    }
    return shown;
}

static void apply_basis(const float basis[9])
{
    float m[12], rows[12];
    memcpy(m, recomp_memory(MATRIX_CURRENT, sizeof m), sizeof m);
    for (unsigned r = 0u; r < 3u; ++r)
        for (unsigned lane = 0u; lane < 4u; ++lane)
            rows[r * 4u + lane] = basis[r * 3u] * m[lane] + basis[r * 3u + 1u] * m[4u + lane] +
                basis[r * 3u + 2u] * m[8u + lane];
    memcpy(recomp_memory(MATRIX_CURRENT, sizeof rows), rows, sizeof rows);
}

/* stage_shared_update_25ee10 (cdecl (stage context)). */
static void custom_stage_update(void)
{
    const uint32_t slot = guest_byte(kernel_arg(1u) + STAGE_CTX_SLOT);
    const CustomStage *s = slot_stage(slot);
    if (s == NULL) {
        sub_0025EE10();
        return;
    }
    drawn_frames = 3u;
    const uint32_t bank = XPR_BANKS + slot * XPR_BANK_STRIDE;
    const uint32_t count = *recomp_memory_u32(bank + XPR_BANK_MODEL_COUNT);
    uint32_t table = *recomp_memory_u32(bank + XPR_BANK_MODELS);
    if (s->has_model_areas) table = area_models(s, slot, table, count);
    custom_stage_lighting_begin(s, slot);
    custom_stage_effects_begin(s, slot);
    custom_stage_screen_update(s, slot, table, count);
    for (unsigned i = 0u; i < s->model_count; ++i) {
        const CustomModel *m = &s->models[i];
        if (m->model_index >= count) continue;
        const uint32_t model = *recomp_memory_u32(table + m->model_index * 4u);
        if (model == 0u) continue;
        /* Retail stage updates (stage14_update, stage51_update) translate by
           +1.0f in Y to match stage_floor_height_at's +1.0f lift. */
        const float pos[3] = {m->pos[0], m->pos[1] + 1.0f, m->pos[2]};
        uint32_t offset[3];
        memcpy(offset, pos, sizeof offset);
        recomp_runtime.registers.ecx = 0u;
        kernel_call_guest(MATRIX_PUSH, NULL, 0u);
        recomp_runtime.registers.ecx = CAMERA_MATRIX;
        kernel_call_guest(MATRIX_LOAD, NULL, 0u);
        kernel_call_guest(MATRIX_TRANSLATE, offset, 3u);
        apply_basis(m->basis);
        custom_stage_effects_draw_model(s, slot, m->model_index, model);
        recomp_runtime.registers.ecx = 1u;
        kernel_call_guest(MATRIX_POP, NULL, 0u);
    }
    custom_stage_lighting_draw(s, slot, table, count);
    custom_stage_effects_end(s, slot, table, count);
    kernel_return_caller_cleanup(0u);
}

void recomp_custom_stages_frame(void)
{
    if (stage_count == 0u) return;
    /* The stage stays loaded in the menus after a fight, but is not drawn there. */
    const bool shown = drawn_frames != 0u && active_stage() != NULL;
    if (drawn_frames != 0u) --drawn_frames;
    float eye[3], right[3];
    static const uint32_t EYE[3] = {0x0087ad6cu, 0x0087ae20u, 0x008783e8u};
    for (unsigned i = 0u; i < 3u; ++i) {
        memcpy(&eye[i], recomp_memory(EYE[i], 4u), 4u);
        memcpy(&right[i], recomp_memory(VIEW_MATRIX + i * 16u, 4u), 4u); /* row vectors: the first column */
    }
    bool muted = false;
    recomp_dsound_buffer_mix_hint(NULL, NULL, &muted);
    custom_stage_sounds_show(shown ? (int)guest_byte(STAGE_SLOT) : -1);
    custom_stage_sounds_listener(eye, right);
    const uint32_t profile = *recomp_memory_u32(PROFILE);
    custom_stage_sounds_set_mix(profile != 0u ? guest_byte(profile + PROFILE_EFFECTS_VOLUME) : 0u, muted);
    custom_stage_sounds_pump(recomp_host_monotonic_ms(), guest_byte(PAUSE_MENU_OPEN) != 0u);
}

/* 0x25ef80 (void): the bloom two retail stages run once a frame's scene is drawn. */
static void custom_stage_scene_drawn(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL) {
        sub_0025EF80();
        return;
    }
    if (s->glow.enabled) custom_stage_glow(s, guest_byte(STAGE_SLOT));
    kernel_return_caller_cleanup(0u);
}

/* stage_area_shift_lookup (0x100e50, cdecl (StageAreaShift *), s8 mode). */
static void custom_stage_area_shift(void)
{
    const CustomStage *s = active_stage();
    /* The fall camera's default script (0x32a90) ends near the ground. A body that only passes through an area is
       near it all the way down the stairs, so the script goes on until the next area. */
    const uint8_t entered = guest_byte(STAGE_AREA);
    const CustomStage *into = s;
    for (unsigned i = 0u; s != NULL && i < s->transition_count; ++i)
        if (s->transitions[i].from_area == entered && s->transitions[i].swap_slot == 1) into = slot_stage(guest_byte(STAGE_SLOT) ^ 1u);
    const bool passes = into != NULL && entered < into->area_count && into->areas[entered].allow_fall;
    const float never = passes ? -1000.0f : 0.0f;
    *recomp_memory(FALL_SCRIPT_END, 1u) = passes ? 2u : 0u;
    memcpy(recomp_memory(FALL_SCRIPT_END_Y, 4u), &never, 4u);
    if (s == NULL) {
        sub_00100E50();
        return;
    }
    for (unsigned i = 0u; i < s->transition_count; ++i) {
        const CustomTransition *t = &s->transitions[i];
        if (t->from_area != entered) continue;
        uint8_t record[20] = {0};
        const uint16_t yaw = (uint16_t)t->yaw;
        float dx = t->dx, dz = t->dz;
        if (t->land[0] < t->land[1] && t->land[2] < t->land[3]) {
            float at[3];
            memcpy(at, recomp_memory(FIGHTER_POSITION + (guest_byte(FALLING_SIDE) & 1u) * FIGHTER_STRIDE, sizeof at), sizeof at);
            dx = at[0] - fminf(fmaxf(at[0] - dx, t->land[0]), t->land[1]);
            dz = at[2] - fminf(fmaxf(at[2] - dz, t->land[2]), t->land[3]);
        }
        memcpy(record, &dx, 4u);
        memcpy(record + 4u, &t->dy, 4u);
        memcpy(record + 8u, &dz, 4u);
        memcpy(record + 12u, &yaw, 2u);
        record[14] = (uint8_t)t->swap_slot;
        record[15] = (uint8_t)t->mode_override;
        record[16] = (uint8_t)t->skip_xform;
        memcpy(recomp_memory(kernel_arg(1u), sizeof record), record, sizeof record);
        /* The fall camera (0x3c8d0) starts anew in the next area only when the stage changes with it. Without that
           the fight camera takes over, and looks at the sky until the body is down. */
        for (unsigned c = 0u; t->swap_slot == 0 && c < CAMERA_COUNT; ++c)
            *recomp_memory(CAMERA_LAST_STAGE + c * CAMERA_STRIDE, 1u) = 0xffu;
        kernel_return_caller_cleanup(t->swap_slot == 1 ? 0u : (uint8_t)t->mode_override);
        return;
    }
    kernel_return_caller_cleanup(0xffu);
}

/* stage_area_allows_fall (0x101d60, cdecl (stage id, area), bool).
   ledge_fall_follow_check (0x1027b0) skips its single-slot slope follow-jump when DL (the stage id)
   is 0, which retail uses for Aerial Gardens (stage 0, the only dual-slot stage with stairs).
   On a paired custom stage's pass-through area (such as Seaside Market's stairs or awning), clear DL
   for that caller so the follower waits on the upper edge until the lower area binds instead of
   jumping early toward the pass-through floor's height and overshooting. */
static void custom_stage_allows_fall(void)
{
    enum { FOLLOW_CHECK_RETURN = 0x00102816u, FALL_BEGINS_RETURN = 0x0010838du };
    const CustomStage *s = find_stage((uint8_t)kernel_arg(1u));
    if (s == NULL) {
        sub_00101D60();
        return;
    }
    const uint8_t area = (uint8_t)kernel_arg(2u);
    if (kernel_arg(0u) == FALL_BEGINS_RETURN && area < s->area_count && s->areas[area].danger_through) {
        kernel_return_caller_cleanup(1u); /* through the wall at once, not when the body is down */
        return;
    }
    const uint32_t allows = area < s->area_count && s->areas[area].allow_fall ? 1u : 0u;
    if (allows != 0u && s->partner_id != 0u && kernel_arg(0u) == FOLLOW_CHECK_RETURN)
        recomp_runtime.registers.edx &= ~0xffu;
    kernel_return_caller_cleanup(allows);
}

static const CustomArea *custom_area(const CustomStage *s, uint32_t area)
{
    return area < s->area_count ? &s->areas[area] : NULL;
}

/* 0x101b80 (cdecl (stage id, collision area), bool): whether a hit on a danger
   wall punishes. 0x103e30 sets the fighter's wall state (0x87ae74) to 4 for
   wall types 0x14, 0x15 and 0x26 on any stage; while this answers true,
   0x107b60 keeps it there for a hit head-on from up to 3 m, and
   stage_boundary_constraint_update (0x107550) sets the danger flag (0xdf3bf0)
   and starts the danger bounce (move table 0x440e88, kind 2). Otherwise it
   falls back to an ordinary wall hit.
   That bounce carries the fighter two meters out through the wall and throws them back, as over the
   ropes of a ring with an exploding floor. "danger_slam" walls are DOA4's live ones (types 0x25 and 0x27): an
   ordinary slam with the danger wall's extra damage, at any angle and distance (DOA4 0x824e6498). 0x101b10
   answers the same for the retail stages that have such walls. 0x106050 asks this one whether a throw into the
   wall becomes the throw made for it: DOA4 does that at types 0x22, 0x23, 0x26 and 0x27 (0x824e9920), so not at the
   Crash Club's 0x25. */
static void custom_stage_danger_walls(void)
{
    enum { WALL_THROW_RETURN = 0x0010608eu };
    const CustomStage *s = find_stage((uint8_t)kernel_arg(1u));
    if (s == NULL) {
        sub_00101B80();
        return;
    }
    const CustomArea *a = custom_area(s, (uint8_t)kernel_arg(2u));
    /* The game starts no fall in a round that is decided, and would leave the fighter behind the wall. */
    const bool decided = a != NULL && a->danger_through && guest_byte(BATTLE_PHASE) == 5u;
    const bool thrown = kernel_arg(0u) == WALL_THROW_RETURN;
    kernel_return_caller_cleanup(a != NULL && a->danger_walls && !decided && (!a->danger_slam || (thrown && a->danger_throws)) ? 1u : 0u);
}

static void custom_stage_live_walls(void)
{
    const CustomStage *s = find_stage((uint8_t)kernel_arg(1u));
    if (s == NULL) {
        sub_00101B10();
        return;
    }
    const CustomArea *a = custom_area(s, (uint8_t)kernel_arg(2u));
    kernel_return_caller_cleanup(a != NULL && a->danger_walls && a->danger_slam ? 1u : 0u);
}

/* fighter_wall_hit_events_update (0x107b60, void): a motion script tells with event 1 or 4 that its fighter is
   slammed on the floor (ops 0x06, 0x88). Retail drops that but on the stages whose floor explodes (0x37, 0x18);
   what is left, 0x107170 turns into damage. "danger_floor" is another such floor: DOA4 keeps the event within 3.6 m
   of the Crash Club's middle (0x82685258). DOA4 halved what the events cost, and life is the same in both games. */
static void custom_stage_wall_hit_events(void)
{
    enum { EVENT = 0x0087ae95u, WALL_STATE = 0x0087ae74u, HIT_KIND = 0x00df3a90u, WALL_AIMED = 0x00df3a38u,
        AIMED_TYPE = 0x00df3e1cu, SLAM_COST = 0x006a8030u };
    /* of the damage, and more: event 1; unused; event 4 (0x6a8030; DOA4 0x82c2a6b8) */
    static const float RETAIL_COST[4] = {0.32009998f, 8.0f, 10.0f, 20.0f}, DOA4_COST[4] = {0.1601f, 4.0f, 10.0f, 10.0f};
    const CustomStage *s = active_stage();
    const CustomArea *a = s != NULL ? custom_area(s, guest_byte(STAGE_AREA)) : NULL;
    if (stage_count != 0u)
        memcpy(recomp_memory(SLAM_COST, sizeof RETAIL_COST), a != NULL && a->danger_floor > 0.0f ? DOA4_COST : RETAIL_COST,
            sizeof RETAIL_COST);
    if (a == NULL || (!a->danger_slam && a->danger_floor <= 0.0f)) {
        sub_00107B60();
        return;
    }
    uint8_t slams[2] = {0u, 0u};
    for (unsigned f = 0u; f < 2u; ++f) {
        const uint8_t event = guest_byte(EVENT + f * FIGHTER_STRIDE), kind = guest_byte(HIT_KIND + f);
        const uint32_t type = *recomp_memory_u32(AIMED_TYPE + f * 4u);
        const float x = guest_float(FIGHTER_POSITION + f * FIGHTER_STRIDE);
        const float z = guest_float(FIGHTER_POSITION + 8u + f * FIGHTER_STRIDE);
        if ((event == 1u || event == 4u) && x * x + z * z < a->danger_floor * a->danger_floor) slams[f] = event;
        /* A fighter knocked at a live wall that the game took for an ordinary hit (DOA4 0x824e69dc). */
        uint8_t *const state = recomp_memory(WALL_STATE + f * FIGHTER_STRIDE, 1u);
        if (a->danger_slam && *state == 1u && (kind == 2u || kind == 4u) && guest_byte(WALL_AIMED + f) == 1u &&
            (type == 0x14u || type == 0x15u || type == 0x26u)) *state = 4u;
    }
    sub_00107B60();
    for (unsigned f = 0u; f < 2u; ++f) {
        uint8_t *const event = recomp_memory(EVENT + f * FIGHTER_STRIDE, 1u);
        if (slams[f] != 0u) *event = slams[f];
        const uint8_t hit = slams[f] != 0u ? CUSTOM_BURST_FLOOR : *event == 2u ? CUSTOM_BURST_WALL : 0u;
        if (hit != 0u) custom_stage_burst_hit(&s->effects.wall_burst, s->id, guest_byte(STAGE_SLOT), f, hit);
    }
}

/* 0x14b010 (cdecl (place *, side), bool): where the other fighter arrives in the area that a fall led to. */
static void custom_stage_follow(void)
{
    const CustomStage *s = active_stage();
    const uint8_t from = guest_byte(STAGE_AREA_LAST);
    for (unsigned i = 0u; s != NULL && i < s->transition_count; ++i) {
        const CustomTransition *t = &s->transitions[i];
        if (t->from_area != guest_byte(STAGE_AREA) || t->from_area == from || !(t->follow[0] < t->follow[1])) continue;
        float at[4] = {0.0f};
        memcpy(at, recomp_memory(FIGHTER_POSITION + (kernel_arg(2u) & 1u) * FIGHTER_STRIDE, 12u), 12u);
        at[0] = fminf(fmaxf(at[0], t->follow[0]), t->follow[1]);
        at[2] = fminf(fmaxf(at[2], t->follow[2]), t->follow[3]);
        at[1] = custom_stage_floor_y(at[0], at[2]);
        memcpy(recomp_memory(kernel_arg(1u), sizeof at), at, sizeof at);
        kernel_return_caller_cleanup(1u);
        return;
    }
    sub_0014B010();
}

/* 0x14c430 (void): apply manifest shadow intensity after the retail ambient row. */
static void custom_stage_shadow(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL) {
        sub_0014C430();
        return;
    }
    kernel_call_lifted(sub_0014C430, NULL, 0u);
    float scale;
    memcpy(&scale, recomp_memory(SHADOW_SCALE, sizeof scale), sizeof scale);
    *recomp_memory_u32(SHADOW_LEVEL) = (uint32_t)(int32_t)((1.0f - s->shadow) * scale);
    kernel_return_caller_cleanup(0u);
}

/* stage_light_table_load (0x118570, cdecl (descriptors, stage id)): the
   manifest's g_stage_light_table rows. Each row's dwords land in a descriptor
   as 0, 2..4, 6..8 and 9..21; dwords 1 and 5 stay as they were. */
static void write_light_descs(const CustomStage *s, uint32_t descs)
{
    for (unsigned l = 0u; l < CUSTOM_LIGHT_COUNT; ++l) {
        uint8_t *desc = recomp_memory(descs + l * LIGHT_DESC_STRIDE, LIGHT_DESC_STRIDE);
        for (unsigned w = 0u; w < CUSTOM_LIGHT_WORDS; ++w)
            memcpy(desc + 4u * (w == 0u ? 0u : w < 4u ? w + 1u : w + 2u), &s->lights[l][w], 4u);
    }
}

static void custom_stage_lights(void)
{
    const CustomStage *s = find_stage((uint8_t)kernel_arg(2u));
    if (s == NULL || !s->has_lights || kernel_arg(2u) >= CUSTOM_RETAIL_STAGE_LIMIT) {
        sub_00118570();
        return;
    }
    write_light_descs(s, kernel_arg(1u));
    kernel_return_caller_cleanup(0u);
}

/* 0x116c30 (cdecl (descriptors)): the fighters' lights, from a table of their own. Stages without
   "scenery" lights keep the retail row they were made with. */
static void custom_stage_fighter_lights(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL || !s->has_lights || !s->scenery.enabled) {
        sub_00116C30();
        return;
    }
    custom_stage_lighting_write_fighters(s, guest_byte(STAGE_SLOT), guest_byte(STAGE_AREA), kernel_arg(1u));
    kernel_return_caller_cleanup(0u);
}

/* stage_fog_update (0x118c90, void): the manifest's g_stage_fog_table row,
   unless the game picks another fog than the stage's. */
static void custom_stage_fog(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL || !s->has_fog || (guest_byte(FOG_MODE_SCENE) == 6u && guest_byte(FOG_MODE_FLAG) != 0u) ||
        guest_byte(FOG_DEMO_FLAG) != 0u) {
        sub_00118C90();
        return;
    }
    memcpy(recomp_memory(FOG, sizeof s->fog), s->fog, sizeof s->fog);
    kernel_call_lifted(sub_00286160, NULL, 0u);
    kernel_return_caller_cleanup(0u);
}

/* wind_reset_for_stage (0x26b300, void): the retail reset, then the stage's
   own wind_gust_configure record. */
static void custom_stage_wind(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL || !s->effects.has_wind) {
        sub_0026B300();
        return;
    }
    kernel_call_lifted(sub_0026B300, NULL, 0u);
    custom_stage_effects_wind(s, guest_byte(STAGE_SLOT));
    kernel_return_caller_cleanup(0u);
}

/* 0x3c8d0 and 0x4b4e0 (cdecl (camera object)): a camera's mode is picked, and does its update. In a "room" they know
   of no walls: beside one, the game's cameras keep changing sides, up to twice a second, and what they ask for is
   fitted into the room below. */
static void camera_without_walls(void (*original)(void))
{
    const CustomStage *s = active_stage();
    if (s == NULL || !s->effects.room) {
        original();
        return;
    }
    const uint32_t args[1] = {kernel_arg(1u)}, walls = *recomp_memory_u32(GROUND_WALL_COUNT);
    *recomp_memory_u32(GROUND_WALL_COUNT) = 0u;
    kernel_call_lifted(original, args, 1u);
    *recomp_memory_u32(GROUND_WALL_COUNT) = walls;
    kernel_return_caller_cleanup(0u);
}

static void custom_stage_camera_pick(void) { camera_without_walls(sub_0003C8D0); }
static void custom_stage_camera_update(void) { camera_without_walls(sub_0004B4E0); }

/* As camera_wall_type_passes (0x33bc0) has it. */
static bool wall_holds_camera(uint8_t type)
{
    switch (type) {
    case 0x10u: case 0x12u: case 0x14u: case 0x16u: case 0x17u:
    case 0x1au: case 0x1cu: case 0x1fu: case 0x21u: case 0x22u: return false;
    default: return type >= 0xfu;
    }
}

/* The arena's walls that hold a camera. */
static unsigned room_walls(CustomRoomWall *walls, unsigned room)
{
    const uint32_t vertices = *recomp_memory_u32(GROUND_VERTICES), segments = *recomp_memory_u32(GROUND_SEGMENTS);
    unsigned count = 0u;
    for (uint32_t i = 0u; i < *recomp_memory_u32(GROUND_WALL_COUNT) && count < room; ++i) {
        uint16_t ends[2];
        const uint8_t type = guest_byte(segments + i * 8u + 6u);
        if (!wall_holds_camera(type)) continue;
        memcpy(ends, recomp_memory(segments + i * 8u, sizeof ends), sizeof ends);
        const float *a = (const float *)recomp_memory(vertices + ends[0] * 12u, 12u);
        const float *b = (const float *)recomp_memory(vertices + ends[1] * 12u, 12u);
        walls[count++] = (CustomRoomWall){a[0], a[2], b[0], b[2]};
    }
    return count;
}

/* camera_constrain_to_stage (0x39390, the camera object in EDI): in a "room", nothing is drawn outside, so every
   camera stays between the walls and under the ceiling, the round's start, throws and replays too. */
static void custom_stage_camera_constrain(void)
{
    const CustomStage *s = active_stage();
    const uint32_t camera = recomp_runtime.registers.edi, index = (camera - CAMERA_OBJECTS) / CAMERA_STRIDE;
    if (s == NULL || !s->effects.room || index >= CAMERA_COUNT) {
        sub_00039390();
        return;
    }
    uint8_t *hold = recomp_memory(camera + CAMERA_WALLS_HOLD, 1u);
    const uint8_t was = *hold;
    *hold = 0u;
    kernel_call_lifted(sub_00039390, NULL, 0u);
    *hold = was;
    CustomRoomWall walls[ROOM_WALL_MAX];
    CustomRoomCamera state;
    float inside[3], eye[3], target[3], fov;
    const uint32_t kept = room_cameras(guest_byte(STAGE_SLOT)) + index * sizeof state;
    memcpy(&state, recomp_memory(kept, sizeof state), sizeof state);
    memcpy(inside, recomp_memory(FIGHTER_POSITION, sizeof inside), sizeof inside);
    memcpy(eye, recomp_memory(camera + CAMERA_EYE_WORK, sizeof eye), sizeof eye);
    memcpy(target, recomp_memory(camera + CAMERA_TARGET_WORK, sizeof target), sizeof target);
    memcpy(&fov, recomp_memory(camera + CAMERA_FOV_WORK, sizeof fov), sizeof fov);
    const CustomArea *a = &s->areas[guest_byte(STAGE_AREA) < s->area_count ? guest_byte(STAGE_AREA) : 0u];
    const float ceiling = a->has_ceiling ? a->ceiling : s->effects.room_ceiling;
    custom_room_camera_fit(&state, walls, room_walls(walls, ROOM_WALL_MAX), ceiling + 1.0f, /* drawn 1.0 higher */
        inside, eye, target, &fov);
    memcpy(recomp_memory(camera + CAMERA_EYE_WORK, sizeof eye), eye, sizeof eye);
    memcpy(recomp_memory(camera + CAMERA_FOV_WORK, sizeof fov), &fov, sizeof fov);
    memcpy(recomp_memory(kept, sizeof state), &state, sizeof state);
    kernel_return_caller_cleanup(0u);
}

/* 0xe5b60 and 0xe5ad0 (cdecl (side, u16 strength)): a move's step or landing, and a body's fall, each with the sound
   of the floor. A stage's shore has sounds of its own; the splash of a fall comes on top. */
static void custom_stage_step(void)
{
    const CustomStage *s = active_stage();
    if (s != NULL && custom_stage_particles_step(&s->effects.particles, kernel_arg(1u), (int16_t)kernel_arg(2u), recomp_stage_scenery.frames)) {
        kernel_return_caller_cleanup(0u);
        return;
    }
    sub_000E5B60();
}

static void custom_stage_body_fall(void)
{
    const CustomStage *s = active_stage();
    if (s != NULL) custom_stage_particles_fall(&s->effects.particles, kernel_arg(1u), recomp_stage_scenery.frames);
    sub_000E5AD0();
}

/* ---- Over a rail (custom_stage_vault.c) ---- */

/* wall_reaction_move_lookup (0x101440, cdecl (side record, row, side)): the move of a fighter who hits a wall. Row 10
   goes over it; stage_boundary_constraint_update asks for that only at a rail that is a stage object. A glancing hit
   (row 5) stays on its side, as in DOA4 (0x824e46a0). */
static void custom_stage_wall_reaction(void)
{
    enum { AIMED_RETURN = 0x001079b6u, ROW_SLAM = 0u, ROW_HIGH_SLAM = 7u, ROW_OVER = 10u };
    const CustomStage *s = active_stage();
    const uint32_t row = kernel_arg(2u) & 0xffu;
    if (s == NULL || kernel_arg(0u) != AIMED_RETURN || (row != ROW_SLAM && row != ROW_HIGH_SLAM) ||
        !custom_stage_vault_flips(&s->effects.vault, s->id, guest_byte(STAGE_SLOT), kernel_arg(3u))) {
        sub_00101440();
        return;
    }
    const uint32_t args[3] = {kernel_arg(1u), ROW_OVER, kernel_arg(3u)};
    kernel_return_caller_cleanup(kernel_call_lifted(sub_00101440, args, 3u));
}

/* wall_throw_is_special (0x106050, cdecl (side), bool): whether a throw at a wall carries this fighter into it. DOA2U
   asks only at a danger wall, DOA4 at a rail (type 0x22) too (0x824e9920), where the fighter then goes over (0x824e46a0).
   shortcut: every throw of DOA2U's table (0x6ac3c8) does so; DOA4's own (anime_cm.bin) keeps some throws on their side,
   but its throws are others. Give the ones that should stay a list once it is known which they are. */
static void custom_stage_wall_throw(void)
{
    const CustomStage *s = active_stage();
    const uint32_t side = kernel_arg(1u);
    unsigned rail;
    if (s == NULL || !custom_stage_vault_aimed(&s->effects.vault, side, &rail)) {
        sub_00106050();
        return;
    }
    kernel_return_caller_cleanup((uint8_t)kernel_call_lifted(sub_0010BBA0, &side, 1u) != 0u ? 1u : 0u);
}

/* 0x100f50 (cdecl (side), bool): whether no wall stops this fighter now. */
static void custom_stage_no_walls(void)
{
    const CustomStage *s = active_stage();
    if (s == NULL || !custom_stage_vault_crossing(&s->effects.vault, s->id, guest_byte(STAGE_SLOT), kernel_arg(1u))) {
        sub_00100F50();
        return;
    }
    kernel_return_caller_cleanup(1u);
}

/* stage_boundary_constraint_update (0x107550, cdecl (the side that falls *)): once a battle update. The game's own stage
   12 has walls that a danger hit goes through; it does there what this does in a "danger_through" area after the bounce
   was started. It adds a danger wall's extra damage at the slam, which a throw made for the wall has already cost: DOA4
   leaves it out then (0x824e46a0). */
static void custom_stage_boundary(void)
{
    enum { REACTION_THROUGH = 1u }; /* a row of 0x440e88 */
    enum { HIT_KIND = 0x00df3a90u, DANGER_DAMAGE = 0x00df38c8u, THROWN = 4u };
    const CustomStage *s = active_stage();
    const CustomArea *a = s != NULL ? custom_area(s, guest_byte(STAGE_AREA)) : NULL;
    const bool through = a != NULL && a->danger_through;
    if (s == NULL || (!through && s->effects.vault.rail_count == 0u)) {
        sub_00107550();
        return;
    }
    const uint32_t falls = kernel_arg(1u);
    uint8_t before[2];
    memcpy(before, recomp_memory(DANGER_FLAG, 2u), sizeof before);
    const uint32_t result = kernel_call_lifted(sub_00107550, &falls, 1u);
    for (uint32_t side = 0u; through && side < 2u; ++side) {
        const uint32_t fighter = FIGHTER_SETUP + side * FIGHTER_STRIDE;
        if (before[side] != 0u || guest_byte(DANGER_FLAG + side) == 0u || guest_byte(fighter + FIGHTER_WALL_STATE) != 4u) continue;
        const uint32_t row[2] = {fighter, REACTION_THROUGH};
        const uint32_t start[2] = {kernel_call_lifted(sub_00101440, row, 2u), side};
        kernel_call_lifted(sub_0010CE00, start, 2u);
        *recomp_memory(fighter + FIGHTER_FALLS, 1u) = 1u;
        *recomp_memory(HIT_KEEPS + side, 1u) = 1u;
        *recomp_memory_u32(falls) = side;
    }
    for (uint32_t side = 0u; side < 2u; ++side)
        if (guest_byte(HIT_KIND + side) == THROWN &&
            custom_stage_vault_crossing(&s->effects.vault, s->id, guest_byte(STAGE_SLOT), side))
            memset(recomp_memory(DANGER_DAMAGE + side * 2u, 2u), 0, 2u);
    custom_stage_vault_update(&s->effects.vault, s->id, guest_byte(STAGE_SLOT));
    kernel_return_caller_cleanup(result);
}

/* motion_script_start (0xe00d0, cdecl (side)) and motion_select (0xe4f50, cdecl (side, motion)): a vault has DOA4's
   script and motion in place of its step's own. */
static void custom_stage_script_start(void)
{
    enum { SCRIPT_AT = 0x008a75fcu };
    const CustomStage *s = active_stage();
    const uint32_t side = kernel_arg(1u);
    uint32_t script, record;
    if (s == NULL || !custom_stage_vault_motion(&s->effects.vault, s->id, guest_byte(STAGE_SLOT), side, &script, &record)) {
        sub_000E00D0();
        return;
    }
    const uint32_t result = kernel_call_lifted(sub_000E00D0, &side, 1u);
    *recomp_memory_u32(SCRIPT_AT + side * 4u) = script;
    kernel_return_caller_cleanup(result);
}

static void custom_stage_motion_select(void)
{
    enum { MOTION_BEGIN = 0x000e48e0u }; /* cdecl (side, record) */
    const CustomStage *s = active_stage();
    const uint32_t args[2] = {kernel_arg(1u), kernel_arg(2u)};
    uint32_t script, record;
    if (s == NULL || !custom_stage_vault_motion(&s->effects.vault, s->id, guest_byte(STAGE_SLOT), args[0], &script, &record)) {
        sub_000E4F50();
        return;
    }
    kernel_call_lifted(sub_000E4F50, args, 2u);
    const uint32_t begin[2] = {args[0], record};
    kernel_call_guest(MOTION_BEGIN, begin, 2u);
    kernel_return_caller_cleanup(0u);
}

RecompFunction recomp_custom_stages_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case 0x00039390u: return custom_stage_camera_constrain;
    case 0x0003c8d0u: return custom_stage_camera_pick;
    case 0x0004b4e0u: return custom_stage_camera_update;
    case 0x000d42c0u: return custom_stage_slot_load_step;
    case 0x00149f90u: return custom_stage_unload;
    case 0x000d46f0u: return custom_stage_sfx_bank;
    case 0x00143b10u: return custom_stage_bind_ground;
    case 0x000c3db0u: return custom_stage_starts;
    case 0x001441b0u: return custom_stage_next_area;
    case 0x00144660u: return custom_stage_collision_area;
    case 0x0025ee10u: return custom_stage_update;
    case 0x0025ef80u: return custom_stage_scene_drawn;
    case 0x000e5b60u: return custom_stage_step;
    case 0x000e5ad0u: return custom_stage_body_fall;
    case 0x000e00d0u: return custom_stage_script_start;
    case 0x000e4f50u: return custom_stage_motion_select;
    case 0x00100f50u: return custom_stage_no_walls;
    case 0x00101440u: return custom_stage_wall_reaction;
    case 0x00106050u: return custom_stage_wall_throw;
    case 0x00107550u: return custom_stage_boundary;
    case 0x00100e50u: return custom_stage_area_shift;
    case 0x00101d60u: return custom_stage_allows_fall;
    case 0x00101b10u: return custom_stage_live_walls;
    case 0x00101b80u: return custom_stage_danger_walls;
    case 0x00107b60u: return custom_stage_wall_hit_events;
    case 0x0014b010u: return custom_stage_follow;
    case 0x0014c430u: return custom_stage_shadow;
    case 0x00116c30u: return custom_stage_fighter_lights;
    case 0x00118570u: return custom_stage_lights;
    case 0x00118c90u: return custom_stage_fog;
    case 0x0026b300u: return custom_stage_wind;
    default: return NULL;
    }
}
