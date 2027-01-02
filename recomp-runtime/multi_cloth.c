/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "multi_cloth_internal.h"
#include "kernel_abi.h"
#include "live_session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    FN_PHYSICS_INIT = 0x000587f0u,
    FN_RENDER_TASK = 0x0005a740u,
    GUEST_PHYSICS_BASE = 0x0080b7a8u,
    GUEST_PHYSICS_STRIDE = 0x0000f994u,
    GUEST_OBJECTS_BASE = 0x00eb34a0u,
    GUEST_BONE_FWD_BASE = 0x00875c20u,
    GUEST_BONE_INV_BASE = 0x0087afa0u,
    GUEST_TASKS_SUSPENDED = 0x008783c9u,
    CAT_HISTORY = 16u,
};

extern void sub_000587F0(void);
extern void sub_0005A740(void);

typedef struct CatRecord {
    uint32_t start;
    uint32_t end;
    char mcl_path[1024];
} CatRecord;

McSlot mc_slots[RECOMP_MULTI_CLOTH_SLOTS];
bool mc_any_loaded;

static CatRecord g_cats[CAT_HISTORY];
static bool g_hidden_frame;
static unsigned g_cat_next;
static uint32_t g_cat_gen;

/* A physics reset seen on a hidden rollback frame, for the next shown one. */
static bool g_pending_reset[RECOMP_MULTI_CLOTH_SLOTS];

void mc_clear_slot(unsigned slot)
{
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    if (mc_slots[slot].layer_count > 0u || mc_slots[slot].chain_count > 0u) ++mc_slots[slot].generation;
    mc_chain_free(&mc_slots[slot]);
    mc_free(&mc_slots[slot]);
    mc_any_loaded = false;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        if (mc_slots[s].layer_count > 0u || mc_slots[s].chain_count > 0u) {
            mc_any_loaded = true;
            break;
        }
    }
}

bool recomp_multi_cloth_load_bytes(unsigned slot, const uint8_t *data, size_t size)
{
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS || data == NULL || size < 16u) return false;
    uint32_t magic, version;
    memcpy(&magic, data, 4u);
    memcpy(&version, data + 4u, 4u);
    if (magic != RECOMP_MULTI_CLOTH_MAGIC) return false;
    mc_clear_slot(slot);
    if (version == RECOMP_MULTI_CLOTH_CHAIN_VERSION) {
        if (!mc_chain_parse(&mc_slots[slot], data, size)) {
            mc_clear_slot(slot);
            return false;
        }
    } else if (!mc_load(&mc_slots[slot], data, size)) {
        return false;
    }
    ++mc_slots[slot].generation;
    mc_any_loaded = true;
    return true;
}

bool mc_load_mcl_file(unsigned slot, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) return false;
    const long end = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    uint8_t *buf = (end >= 16 && end <= 8 * 1024 * 1024 && fseek(f, 0, SEEK_SET) == 0)
        ? (uint8_t *)malloc((size_t)end) : NULL;
    const bool ok = buf != NULL && fread(buf, 1u, (size_t)end, f) == (size_t)end;
    fclose(f);
    const bool loaded = ok && recomp_multi_cloth_load_bytes(slot, buf, (size_t)end);
    free(buf);
    if (loaded) {
        fprintf(stderr, "recomp multi-cloth: slot %u loaded %u layers from %s\n",
            slot, mc_slots[slot].layer_count + mc_slots[slot].chain_count, path);
    }
    return loaded;
}

void recomp_multi_cloth_reset(void)
{
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        mc_clear_slot(s);
    }
    memset(g_cats, 0, sizeof g_cats);
    memset(g_pending_reset, 0, sizeof g_pending_reset);
    g_cat_next = 0u;
    ++g_cat_gen;
    g_hidden_frame = false;
    mc_any_loaded = false;
}

static void clear_overlapping_cats(uint32_t guest_address, uint32_t size)
{
    const bool has_span = size > 0u && size <= UINT32_MAX - guest_address;
    const uint32_t end = has_span ? guest_address + size : guest_address;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start == 0u) continue;
        const bool overlaps = has_span
            ? (g_cats[i].start < end && guest_address < g_cats[i].end)
            : (g_cats[i].start == guest_address || (guest_address >= g_cats[i].start && guest_address < g_cats[i].end));
        if (overlaps) {
            ++g_cat_gen;
            g_cats[i].start = 0u;
            g_cats[i].end = 0u;
            g_cats[i].mcl_path[0] = '\0';
        }
    }
}

void recomp_multi_cloth_note_cat(uint32_t guest_address, uint32_t size, const char *cat_path)
{
    if (cat_path == NULL || size == 0u || size > UINT32_MAX - guest_address) {
        clear_overlapping_cats(guest_address, size <= UINT32_MAX - guest_address ? size : 0u);
        return;
    }
    const size_t len = strlen(cat_path);
    if (len < 4u || len + 1u > sizeof g_cats[0].mcl_path) {
        clear_overlapping_cats(guest_address, size);
        return;
    }
    const char *ext = cat_path + len - 4u;
    if (ext[0] != '.' ||
        (ext[1] != 'c' && ext[1] != 'C') ||
        (ext[2] != 'a' && ext[2] != 'A') ||
        (ext[3] != 't' && ext[3] != 'T')) {
        clear_overlapping_cats(guest_address, size);
        return;
    }
    clear_overlapping_cats(guest_address, size);
    unsigned idx = g_cat_next % CAT_HISTORY;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start == 0u) {
            idx = i;
            break;
        }
    }
    if (idx == (g_cat_next % CAT_HISTORY)) ++g_cat_next;
    ++g_cat_gen;
    g_cats[idx].start = guest_address;
    g_cats[idx].end = guest_address + size;
    memcpy(g_cats[idx].mcl_path, cat_path, len - 4u);
    memcpy(g_cats[idx].mcl_path + len - 4u, ".mcl", 5u);
}

static const char *find_mcl_for_phys(uint32_t phys_table)
{
    if (phys_table == 0u) return NULL;
    for (unsigned i = 0u; i < CAT_HISTORY; ++i) {
        if (g_cats[i].start != 0u && phys_table >= g_cats[i].start && phys_table < g_cats[i].end) {
            return g_cats[i].mcl_path;
        }
    }
    return NULL;
}

static bool guest_span_valid(uint32_t address, size_t width, uint32_t alignment)
{
    if (address == 0u || address % alignment != 0u) return false;
    const uint32_t window = address & ~(RECOMP_XBOX_RAM_SIZE - 1u);
    const uint32_t offset = address & (RECOMP_XBOX_RAM_SIZE - 1u);
    return (window == 0u || window == RECOMP_XBOX_CACHED_ALIAS ||
        window == RECOMP_XBOX_PHYSICAL_ALIAS) && width <= RECOMP_XBOX_RAM_SIZE - offset;
}

bool mc_object_vertex_buffer(uint32_t obj_table, uint16_t obj, uint32_t *vb, uint32_t *vb_bytes)
{
    const uint32_t obj_ptr = *recomp_memory_u32(obj_table + (uint32_t)obj * 4u);
    /* XPR objects follow packed 16-bit index lists, so their fields
       may straddle a word boundary. The resource handles stay aligned. */
    if (!guest_span_valid(obj_ptr, 0x28u, 2u)) return false;
    uint32_t vn, vb_handle;
    memcpy(&vn, recomp_memory(obj_ptr + 0x20u, 4u), sizeof vn);
    memcpy(&vb_handle, recomp_memory(obj_ptr + 0x24u, 4u), sizeof vb_handle);
    if (!guest_span_valid(vb_handle, 8u, 4u) || vn == 0u || vn > RECOMP_XBOX_RAM_SIZE / 32u) return false;
    *vb = *recomp_memory_u32(vb_handle + 4u) & (RECOMP_XBOX_RAM_SIZE - 1u);
    *vb_bytes = vn * 32u;
    return true;
}

static void write_layer(const McLayer *l, const float m_target_inv[16], uint32_t obj_table)
{
    uint16_t cached_obj = 0xffffu;
    uint32_t cached_vb = 0u;
    uint32_t cached_vb_bytes = 0u;
    for (uint32_t w = 0u; w < l->write_count; ++w) {
        const McWrite *wr = &l->writes[w];
        if (wr->obj != cached_obj) {
            cached_obj = wr->obj;
            if (!mc_object_vertex_buffer(obj_table, wr->obj, &cached_vb, &cached_vb_bytes)) {
                cached_vb = 0u;
                cached_vb_bytes = 0u;
            }
        }
        if (cached_vb == 0u || cached_vb_bytes < 24u) continue;
        const uint32_t off = wr->vb_offset & 0x7fffffffu;
        if ((off & 31u) != 0u || off > cached_vb_bytes - 24u ||
            cached_vb > RECOMP_XBOX_RAM_SIZE - 24u - off) {
            continue;
        }
        float vertex[6];
        if (!mc_vertex(l, wr, m_target_inv, vertex)) continue;
        memcpy(recomp_memory(cached_vb + off, 24u), vertex, sizeof vertex);
    }
}

void recomp_multi_cloth_step_slot(unsigned bone_slot, unsigned phys_slot, bool force_reset)
{
    if (phys_slot >= RECOMP_MULTI_CLOTH_SLOTS || bone_slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    McSlot *slot = &mc_slots[phys_slot];
    if (slot->layer_count == 0u && slot->chain_count == 0u) return;

    const bool paused = *recomp_memory(GUEST_TASKS_SUSPENDED, 1u) != 0u;
    const uint32_t obj_table = GUEST_OBJECTS_BASE + (phys_slot << 9);
    float bone_fwd[MC_BONE_COUNT][16];
    float bone_inv[MC_BONE_COUNT][16];
    memcpy(bone_fwd, recomp_memory(GUEST_BONE_FWD_BASE + (bone_slot << 11), sizeof bone_fwd), sizeof bone_fwd);
    memcpy(bone_inv, recomp_memory(GUEST_BONE_INV_BASE + (bone_slot << 11), sizeof bone_inv), sizeof bone_inv);

    if (slot->chain_count > 0u) {
        float floor_y = bone_fwd[3][13];
        if (bone_fwd[9][13] < floor_y) floor_y = bone_fwd[9][13];
        floor_y -= 0.04f;
        mc_chain_step(slot, bone_fwd, bone_inv, obj_table, floor_y, force_reset, paused, !g_hidden_frame);
        return;
    }

    mc_step(slot, bone_fwd, bone_inv, force_reset, paused);
    for (uint32_t i = 0u; i < slot->layer_count; ++i) {
        const McLayer *l = &slot->layers[i];
        write_layer(l, bone_inv[l->target_bone], obj_table);
    }
}

void recomp_multi_cloth_physics_init_with_base(RecompFunction base)
{
    const uint32_t slot = kernel_arg(1u);
    const uint32_t phys_table = kernel_arg(2u);
    (base != NULL ? base : sub_000587F0)();
    if (slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    const char *mcl = find_mcl_for_phys(phys_table);
    if (mcl == NULL || !mc_load_mcl_file(slot, mcl)) {
        mc_clear_slot(slot);
    }
}

static void physics_init_hook(void)
{
    recomp_multi_cloth_physics_init_with_base(sub_000587F0);
}

void recomp_multi_cloth_render_task_with_base(RecompFunction base)
{
    const unsigned bone_slot = (uint8_t)kernel_arg(1u);
    const unsigned phys_slot = (uint8_t)kernel_arg(2u);
    bool force_reset = false;
    if (phys_slot < RECOMP_MULTI_CLOTH_SLOTS && (mc_slots[phys_slot].layer_count > 0u || mc_slots[phys_slot].chain_count > 0u)) {
        force_reset = *recomp_memory(GUEST_PHYSICS_BASE + phys_slot * GUEST_PHYSICS_STRIDE, 1u) == 0xffu;
    }
    (base != NULL ? base : sub_0005A740)();
    if (!mc_any_loaded || phys_slot >= RECOMP_MULTI_CLOTH_SLOTS) return;
    /* The base task clears the reset flag, so a hidden frame's reset waits here. */
    if (force_reset) g_pending_reset[phys_slot] = true;
    /* Only draws read the cloth: it moves once per shown frame and does not rewind. */
    if (recomp_live_skip_hidden_draw()) return;
    force_reset = g_pending_reset[phys_slot];
    g_pending_reset[phys_slot] = false;
    recomp_multi_cloth_step_slot(bone_slot, phys_slot, force_reset);
}

void recomp_multi_cloth_set_hidden_frame(bool hidden)
{
    g_hidden_frame = hidden;
}

static void render_task_hook(void)
{
    recomp_multi_cloth_render_task_with_base(sub_0005A740);
}

RecompFunction recomp_multi_cloth_lookup_manual(uint32_t guest_address)
{
    switch (guest_address) {
    case FN_PHYSICS_INIT: return physics_init_hook;
    case FN_RENDER_TASK: return render_task_hook;
    default: return NULL;
    }
}

typedef struct McSavedState {
    uint32_t slot_gen[RECOMP_MULTI_CLOTH_SLOTS];
    uint32_t cat_gen;
    size_t blob_bytes;
    size_t blob_cap;
    uint8_t *blob;
    bool failed;
    bool no_rewind; /* a session whose hidden frames leave the cloth alone */
    bool pending_reset[RECOMP_MULTI_CLOTH_SLOTS];
} McSavedState;

static size_t layer_state_bytes(const McLayer *l)
{
    return 16u + (size_t)l->node_count * 9u * sizeof(float);
}

static size_t current_blob_bytes(void)
{
    if (!mc_any_loaded) return 0u;
    size_t total = 0u;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            total += layer_state_bytes(&mc_slots[s].layers[i]);
        }
        total += mc_chain_state_bytes(&mc_slots[s]);
    }
    return total;
}

size_t recomp_multi_cloth_state_size(void)
{
    return sizeof(McSavedState);
}

void recomp_multi_cloth_state_save(void *state)
{
    McSavedState *out = (McSavedState *)state;
    uint8_t *buf = out->blob;
    size_t cap = out->blob_cap;
    memset(out, 0, sizeof *out);
    out->blob = buf;
    out->blob_cap = cap;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        out->slot_gen[s] = mc_slots[s].generation;
    }
    out->cat_gen = g_cat_gen;
    memcpy(out->pending_reset, g_pending_reset, sizeof g_pending_reset);
    out->no_rewind = recomp_live_skips_hidden_draws();
    if (out->no_rewind) return;
    const size_t total = current_blob_bytes();
    if (total == 0u) return;
    if (total > cap) {
        uint8_t *grown = (uint8_t *)malloc(total);
        if (grown == NULL) {
            out->failed = true;
            return;
        }
        free(buf);
        buf = grown;
        cap = total;
        out->blob = buf;
        out->blob_cap = cap;
    }
    uint8_t *p = buf;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            const McLayer *l = &mc_slots[s].layers[i];
            const uint32_t init_flag = l->initialized ? 1u : 0u;
            const size_t vec_bytes = (size_t)l->node_count * 3u * sizeof(float);
            memcpy(p, &init_flag, 4u); p += 4u;
            memcpy(p, l->last_anchor, 12u); p += 12u;
            memcpy(p, l->pos, vec_bytes); p += vec_bytes;
            memcpy(p, l->prev, vec_bytes); p += vec_bytes;
            memcpy(p, l->norm, vec_bytes); p += vec_bytes;
        }
        p = mc_chain_state_save(&mc_slots[s], p);
    }
    out->blob_bytes = total;
}

void recomp_multi_cloth_state_release(void *state)
{
    McSavedState *saved = (McSavedState *)state;
    free(saved->blob);
    saved->blob = NULL;
    saved->blob_bytes = 0u;
    saved->blob_cap = 0u;
    saved->failed = false;
}

bool recomp_multi_cloth_state_restorable(const void *state, size_t size)
{
    if (size != sizeof(McSavedState)) return false;
    const McSavedState *saved = (const McSavedState *)state;
    if (saved->failed || saved->cat_gen != g_cat_gen) return false;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        if (saved->slot_gen[s] != mc_slots[s].generation) return false;
    }
    if (saved->no_rewind) return true;
    if (saved->blob_bytes != current_blob_bytes()) return false;
    return saved->blob_bytes == 0u || saved->blob != NULL;
}

void recomp_multi_cloth_state_restore(const void *state)
{
    if (!recomp_multi_cloth_state_restorable(state, sizeof(McSavedState))) return;
    const McSavedState *saved = (const McSavedState *)state;
    memcpy(g_pending_reset, saved->pending_reset, sizeof g_pending_reset);
    if (saved->blob_bytes == 0u) return;
    const uint8_t *p = saved->blob;
    for (unsigned s = 0u; s < RECOMP_MULTI_CLOTH_SLOTS; ++s) {
        for (uint32_t i = 0u; i < mc_slots[s].layer_count; ++i) {
            McLayer *l = &mc_slots[s].layers[i];
            uint32_t init_flag = 0u;
            const size_t vec_bytes = (size_t)l->node_count * 3u * sizeof(float);
            memcpy(&init_flag, p, 4u); p += 4u;
            l->initialized = init_flag != 0u;
            memcpy(l->last_anchor, p, 12u); p += 12u;
            memcpy(l->pos, p, vec_bytes); p += vec_bytes;
            memcpy(l->prev, p, vec_bytes); p += vec_bytes;
            memcpy(l->norm, p, vec_bytes); p += vec_bytes;
        }
        p = mc_chain_state_restore(&mc_slots[s], p);
    }
}

bool recomp_multi_cloth_state_equal(const void *left, const void *right, size_t size)
{
    if (size != sizeof(McSavedState)) return false;
    const McSavedState *a = (const McSavedState *)left;
    const McSavedState *b = (const McSavedState *)right;
    if (a->failed || b->failed || a->cat_gen != b->cat_gen || a->blob_bytes != b->blob_bytes) return false;
    if (memcmp(a->slot_gen, b->slot_gen, sizeof a->slot_gen) != 0) return false;
    if (a->blob_bytes == 0u) return true;
    return a->blob != NULL && b->blob != NULL && memcmp(a->blob, b->blob, a->blob_bytes) == 0;
}
