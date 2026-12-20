/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "christie_internal.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* The win camera rows every fighter's list starts with (mode 0xb, 0x78),
   then the end row (state 2). Not another fighter's list: its later rows
   are that fighter's own moves, which hers would set off mid-fight. */
uint32_t christie_install_pose_cameras(void)
{
    const uint32_t size = (WINS + 1u) * POSE_ROW;
    const uint32_t list = recomp_runner_alloc(size, 4u);
    if (list == 0u) return 0u;
    memset(recomp_memory(list, size), 0, size);
    for (uint32_t i = 0u; i < WINS; ++i) {
        const uint32_t row = list + i * POSE_ROW;
        christie_put_u16(row + 2u, (uint16_t)(FIRST_WIN + i));
        *recomp_memory_u32(row + 8u) = 0xffffffffu;
        christie_put_u16(row + 12u, 0x0bu);
        christie_put_u16(row + 14u, 0xffffu);
        christie_put_u16(row + 16u, 0x78u);
    }
    christie_put_u16(list + WINS * POSE_ROW, 2u);
    *recomp_memory_u32(list + WINS * POSE_ROW + 4u) = 0x3f800000u;
    return list;
}

/* Helena's pose camera list with her Christie pair tag win move (0x1c2, mode 0xc,
   120 frames, as DOA3 0x3dd458 has for 0xf5) prepended ahead of her 14 stock rows. */
uint32_t christie_install_helena_pose_cameras(void)
{
    const uint32_t stock_size = HELENA_POSE_CAMERA_ROWS * POSE_ROW;
    const uint32_t list = recomp_runner_alloc(POSE_ROW + stock_size, 4u);
    if (list == 0u) return 0u;
    memset(recomp_memory(list, POSE_ROW), 0, POSE_ROW);
    christie_put_u16(list + 2u, TAG_WIN_HELENA);
    *recomp_memory_u32(list + 8u) = 0xffffffffu;
    christie_put_u16(list + 12u, 0x0cu);
    christie_put_u16(list + 14u, 0xffffu);
    christie_put_u16(list + 16u, 0x78u);
    memcpy(recomp_memory(list + POSE_ROW, stock_size),
           recomp_memory(DISC_HELENA_POSE_CAMERAS, stock_size), stock_size);
    return list;
}

/* Her 9 DOA3 victory-pose camera trajectories (0xa8..0xac and 0xd4..0xd7) for
   g_character_win_camera_tables (0x63f5e8): {pose_ptrs, 9} -> {var_ptr, 1} ->
   80-byte record. Returns 0 when win_cameras.bin is absent or invalid. */
uint32_t christie_install_win_cameras(void)
{
    static const uint32_t float_offs[14] = {
        8u, 12u, 16u, 20u, 24u, 28u, 32u,
        44u, 48u, 52u, 56u, 60u, 64u, 68u,
    };
    const uint32_t raw_size = WIN_CAMERA_POSES * WIN_CAMERA_RECORD;
    uint8_t raw[WIN_CAMERA_POSES * WIN_CAMERA_RECORD];
    char path[1100];
    snprintf(path, sizeof path, "%s/win_cameras.bin", christie.folder);
    FILE *file = fopen(path, "rb");
    if (file == NULL) return 0u;
    const long len = fseek(file, 0, SEEK_END) == 0 ? ftell(file) : -1;
    const bool ok = len == (long)raw_size && fseek(file, 0, SEEK_SET) == 0 &&
        fread(raw, 1u, raw_size, file) == raw_size;
    fclose(file);
    if (!ok) return 0u;
    for (uint32_t i = 0u; i < WIN_CAMERA_POSES; ++i) {
        const uint8_t *rec = raw + i * WIN_CAMERA_RECORD;
        int32_t dur;
        memcpy(&dur, rec + 72u, sizeof dur);
        if (dur <= 0) return 0u;
        for (uint32_t f = 0u; f < 14u; ++f) {
            float v;
            memcpy(&v, rec + float_offs[f], sizeof v);
            if (!isfinite(v)) return 0u;
        }
    }
    const uint32_t var_ptrs_off = raw_size;
    const uint32_t subs_off = var_ptrs_off + WIN_CAMERA_POSES * 4u;
    const uint32_t pose_ptrs_off = subs_off + WIN_CAMERA_POSES * 8u;
    const uint32_t desc_off = pose_ptrs_off + WIN_CAMERA_POSES * 4u;
    const uint32_t total = desc_off + 8u;
    const uint32_t base = recomp_runner_alloc(total, 4u);
    if (base == 0u) return 0u;
    memset(recomp_memory(base, total), 0, total);
    memcpy(recomp_memory(base, raw_size), raw, raw_size);
    for (uint32_t i = 0u; i < WIN_CAMERA_POSES; ++i) {
        *recomp_memory_u32(base + var_ptrs_off + i * 4u) = base + i * WIN_CAMERA_RECORD;
        *recomp_memory_u32(base + subs_off + i * 8u) = base + var_ptrs_off + i * 4u;
        christie_put_u16(base + subs_off + i * 8u + 4u, 1u);
        *recomp_memory_u32(base + pose_ptrs_off + i * 4u) = base + subs_off + i * 8u;
    }
    *recomp_memory_u32(base + desc_off) = base + pose_ptrs_off;
    christie_put_u16(base + desc_off + 4u, (uint16_t)WIN_CAMERA_POSES);
    return base + desc_off;
}

/* Links one of her Character Select scripts to its own streams. */
static bool link_streams(uint32_t script, uint32_t size, uint32_t stream)
{
    const ChristieAssets *const a = &christie.assets;
    uint32_t x = 0u, op = 0u, words = 0u;
    for (; x + 4u <= size && op != STREAMS; x += 4u * (words != 0u ? words : 1u)) {
        op = christie_get_u16(script + x);
        words = christie_get_u16(script + x + 2u);
        if (op == SCRIPT_LINK) {
            const uint32_t channel = *recomp_memory_u32(script + x + 4u);
            if (words != 3u || channel >= CAMERA_TABLES - 1u) return false;
            *recomp_memory_u32(script + x + 8u) = a->disc_tables[1u + channel][0] + stream;
        }
    }
    for (uint32_t channel = 0u; channel < CAMERA_TABLES - 1u; ++channel) {
        while (x + 4u <= size && *recomp_memory_u32(script + x) == 0u) x += 4u;
        if (x + 4u > size) return false;
        *recomp_memory_u32(a->her_tables[1u + channel] + (a->disc_tables[1u + channel][0] + stream) * 4u) = script + x;
        do {
            if (x + 4u > size) return false;
            op = christie_get_u16(script + x);
            words = christie_get_u16(script + x + 2u);
            x += 4u * (words != 0u ? words : 1u);
        } while (op != STREAM_END);
    }
    return true;
}

/* Rewrites a throw camera script's relative alt-script and stream indices into
   runner-memory table indices, starting at base_scr and base_st[0..3]. */
static bool link_throw_script(uint32_t payload, uint32_t payload_size, uint32_t start,
    uint32_t nscr, const uint32_t nst[4], uint32_t base_scr, const uint32_t base_st[4])
{
    uint32_t x = start;
    while (payload_size >= 4u && x <= payload_size - 4u) {
        const uint16_t op = christie_get_u16(payload + x);
        const uint32_t words = christie_get_u16(payload + x + 2u);
        if (words == 0u || words > (payload_size - x) / 4u) return false;
        if (op == SCRIPT_ALT) {
            if (words != 3u) return false;
            const uint32_t alt = *recomp_memory_u32(payload + x + 8u);
            if (alt >= nscr) return false;
            *recomp_memory_u32(payload + x + 8u) = base_scr + alt;
        } else if (op == SCRIPT_LINK) {
            if (words != 3u) return false;
            const uint32_t ch = *recomp_memory_u32(payload + x + 4u);
            const uint32_t st = *recomp_memory_u32(payload + x + 8u);
            if (ch >= CAMERA_TABLES - 1u || st >= nst[ch]) return false;
            *recomp_memory_u32(payload + x + 8u) = base_st[ch] + st;
        }
        x += 4u * words;
        if (op == STREAMS) return true;
    }
    return false;
}

/* Clone DOA2U's built-in slope-throw camera rows from Tina (0x168 -> e1) and
   Jann Lee (0x144 -> e2, Tina 0x16a for stages Jann lacks), keeping Camera A. */
static uint32_t collect_slope_cameras(uint8_t *dst, uint32_t cap)
{
    if (!christie.edge_throws) return 0u;
    const uint16_t e1 = christie_buf_u16(christie.edges, 4u);
    const uint16_t e2 = christie_buf_u16(christie.edges, EDGE_ROW + 4u);
    const struct { uint32_t donor; uint16_t src; uint16_t dst; bool skip_any; } passes[] = {
        {TINA, TINA_EDGE1, e1, false},
        {JANN, JANN_EDGE2, e2, true},
        {TINA, TINA_EDGE2, e2, false},
    };
    uint32_t count = 0u;
    for (size_t pass = 0u; pass < sizeof passes / sizeof passes[0]; ++pass) {
        const uint32_t table = *recomp_memory_u32(MOVE_CAMERAS + 4u * passes[pass].donor);
        if (table == 0u) continue;
        for (uint32_t p = table; ; p += POSE_ROW) {
            const int16_t state = (int16_t)christie_get_u16(p);
            if (state >= 2) break;
            const uint16_t move = christie_get_u16(p + 2u);
            const int16_t stage = (int16_t)christie_get_u16(p + 8u);
            if (move != passes[pass].src || (passes[pass].skip_any && stage < 0)) continue;
            const int16_t area = (int16_t)christie_get_u16(p + 10u);
            bool seen = false;
            for (uint32_t j = 0u; j < count; ++j) {
                if (christie_buf_u16(dst, j * POSE_ROW + 2u) == passes[pass].dst &&
                    (int16_t)christie_buf_u16(dst, j * POSE_ROW + 8u) == stage &&
                    (int16_t)christie_buf_u16(dst, j * POSE_ROW + 10u) == area) {
                    seen = true;
                    break;
                }
            }
            if (seen) continue;
            if (count >= cap) break;
            memcpy(dst + count * POSE_ROW, recomp_memory(p, POSE_ROW), POSE_ROW);
            memcpy(dst + count * POSE_ROW + 2u, &passes[pass].dst, 2u);
            ++count;
        }
    }
    return count;
}

/* Lift cloned slope-chase camera eye and look-at target from the slope cut onward. */
static const float SLOPE_TGT_LIFT = 0.80f;
static const float SLOPE_EYE_LIFT = 0.40f;

static uint32_t measure_camera_stream(uint32_t addr, uint32_t *cut_t)
{
    if (addr == 0u) return 0u;
    uint32_t x = 0u, t = 0u, found = 0u;
    for (uint32_t n = 0u; n < 512u; ++n) {
        const uint16_t op = christie_get_u16(addr + x);
        const uint16_t words = christie_get_u16(addr + x + 2u);
        if (words == 0u) return 0u;
        if (op == 8u && words >= 2u) t += *recomp_memory_u32(addr + x + 4u);
        else if (op == 2u && t > 0u && found == 0u) found = t;
        x += 4u * (uint32_t)words;
        if (op == STREAM_END) {
            if (cut_t != NULL) *cut_t = found;
            return x;
        }
    }
    return 0u;
}

static void raise_camera_stream_y(uint32_t addr, uint32_t size, uint32_t cut_t, float dy)
{
    uint32_t x = 0u, t = 0u;
    while (x + 4u <= size) {
        const uint16_t op = christie_get_u16(addr + x);
        const uint16_t words = christie_get_u16(addr + x + 2u);
        if (words == 0u || x + 4u * (uint32_t)words > size) break;
        if (op == 8u && words >= 2u) {
            t += *recomp_memory_u32(addr + x + 4u);
        } else if (t >= cut_t) {
            uint32_t pts = 0u;
            if (op == 2u && words == 9u) pts = 2u;
            else if (op == 5u && words == 6u) pts = 1u;
            else if (op == 3u && words == 15u) pts = 4u;
            for (uint32_t k = 0u; k < pts; ++k) {
                float y;
                const uint32_t at = addr + x + 16u + 12u * k;
                memcpy(&y, recomp_memory(at, 4u), 4u);
                y += dy;
                memcpy(recomp_memory(at, 4u), &y, 4u);
            }
        }
        x += 4u * (uint32_t)words;
        if (op == STREAM_END) break;
    }
}

static uint32_t measure_slope_script(uint32_t addr, uint32_t *alt_out, uint32_t *ch0_out, uint32_t *ch1_out)
{
    if (addr == 0u) return 0u;
    uint32_t x = 0u, alt = UINT32_MAX, ch0 = UINT32_MAX, ch1 = UINT32_MAX;
    for (uint32_t n = 0u; n < 64u; ++n) {
        const uint16_t op = christie_get_u16(addr + x);
        const uint16_t words = christie_get_u16(addr + x + 2u);
        if (words == 0u) return 0u;
        if (op == SCRIPT_ALT && words == 3u) alt = *recomp_memory_u32(addr + x + 8u);
        else if (op == SCRIPT_LINK && words == 3u) {
            const uint32_t ch = *recomp_memory_u32(addr + x + 4u);
            const uint32_t st = *recomp_memory_u32(addr + x + 8u);
            if (ch == 0u) ch0 = st;
            else if (ch == 1u) ch1 = st;
        }
        x += 4u * (uint32_t)words;
        if (op == STREAMS) {
            if (alt_out != NULL) *alt_out = alt;
            if (ch0_out != NULL) *ch0_out = ch0;
            if (ch1_out != NULL) *ch1_out = ch1;
            return x;
        }
    }
    return 0u;
}

typedef struct ThrowCameraBlob {
    uint8_t *data;
    uint32_t hdr[6];
    uint32_t rows_off, offs_off, payload_off, payload_size;
    bool valid;
} ThrowCameraBlob;

static void load_throw_camera_blob(const char *name, ThrowCameraBlob *out)
{
    memset(out, 0, sizeof *out);
    out->data = (uint8_t *)malloc(THROW_CAMERA_MAX);
    if (out->data == NULL) return;
    char path[1100];
    snprintf(path, sizeof path, "%s/%s", christie.folder, name);
    FILE *file = fopen(path, "rb");
    const size_t size = file != NULL ? fread(out->data, 1u, THROW_CAMERA_MAX, file) : 0u;
    if (file != NULL) fclose(file);
    if (size < THROW_CAMERA_HEADER || size >= THROW_CAMERA_MAX) return;
    memcpy(out->hdr, out->data, sizeof out->hdr);
    bool ok = out->hdr[0] > 0u && out->hdr[0] <= THROW_CAMERA_LIMIT && out->hdr[1] <= THROW_CAMERA_LIMIT;
    uint32_t total_offs = out->hdr[1];
    for (uint32_t ch = 0u; ch < 4u; ++ch) {
        ok = ok && out->hdr[2u + ch] <= THROW_CAMERA_LIMIT;
        total_offs += out->hdr[2u + ch];
    }
    out->rows_off = THROW_CAMERA_HEADER;
    out->offs_off = out->rows_off + out->hdr[0] * POSE_ROW;
    out->payload_off = out->offs_off + total_offs * 4u;
    if (!ok || out->payload_off > size) return;
    out->payload_size = (uint32_t)size - out->payload_off;
    ok = (out->payload_size & 3u) == 0u;
    for (uint32_t k = 0u; ok && k < total_offs; ++k) {
        uint32_t off;
        memcpy(&off, out->data + out->offs_off + k * 4u, 4u);
        ok = (off & 3u) == 0u && out->payload_size >= 4u && off <= out->payload_size - 4u;
    }
    out->valid = ok;
}

static bool install_throw_camera_scripts(const ThrowCameraBlob *blob, uint32_t base_scr, const uint32_t base_st[4])
{
    const ChristieAssets *const a = &christie.assets;
    if (base_scr + blob->hdr[1] > 0x7fffu) return false;
    const uint32_t payload = blob->payload_size != 0u ? recomp_runner_alloc(blob->payload_size, 4u) : 0u;
    if (blob->payload_size != 0u && payload == 0u) return false;
    if (blob->payload_size != 0u)
        memcpy(recomp_memory(payload, blob->payload_size), blob->data + blob->payload_off, blob->payload_size);
    uint32_t k = 0u;
    for (uint32_t i = 0u; i < blob->hdr[1]; ++i, ++k) {
        uint32_t off;
        memcpy(&off, blob->data + blob->offs_off + k * 4u, 4u);
        *recomp_memory_u32(a->her_tables[0] + (base_scr + i) * 4u) = payload + off;
    }
    for (uint32_t ch = 0u; ch < 4u; ++ch) {
        for (uint32_t i = 0u; i < blob->hdr[2u + ch]; ++i, ++k) {
            uint32_t off;
            memcpy(&off, blob->data + blob->offs_off + k * 4u, 4u);
            *recomp_memory_u32(a->her_tables[1u + ch] + (base_st[ch] + i) * 4u) = payload + off;
        }
    }
    for (uint32_t i = 0u; i < blob->hdr[1]; ++i) {
        uint32_t off;
        memcpy(&off, blob->data + blob->offs_off + i * 4u, 4u);
        if (!link_throw_script(payload, blob->payload_size, off, blob->hdr[1], blob->hdr + 2, base_scr, base_st))
            return false;
    }
    return true;
}

/* Extend the camera script table and its channels' stream tables with her
   Character Select preview scripts (cameras.bin), DOA3 throw/hold cameras
   (throw_cameras.bin), Helena's Christie pair-throw camera (helena_cameras.bin),
   and lifted DOA2U slope-chase scripts (when edges.bin). */
bool christie_install_cameras(void)
{
    ChristieAssets *const a = &christie.assets;
    uint8_t scripts[ON_SCRIPT_SIZE + PICKED_SCRIPT_SIZE];
    ThrowCameraBlob throw_blob, helena_blob;
    memset(&throw_blob, 0, sizeof throw_blob);
    memset(&helena_blob, 0, sizeof helena_blob);
    uint8_t *slope_rows = (uint8_t *)malloc(SLOPE_CAMERA_CAP * POSE_ROW);
    if (slope_rows == NULL) return false;
    struct slope_clone {
        uint32_t orig_scr, orig_alt, orig_ch0, orig_ch1;
        uint32_t scr_size, ch0_size, ch1_size, cut_t;
    } slope_clones[SLOPE_SCRIPT_CAP];

    bool ok_result = false;
    char path[1100];
    snprintf(path, sizeof path, "%s/cameras.bin", christie.folder);
    FILE *file = fopen(path, "rb");
    const bool has_preview = file != NULL && fread(scripts, 1u, sizeof scripts, file) == sizeof scripts;
    if (file != NULL) fclose(file);

    load_throw_camera_blob("throw_cameras.bin", &throw_blob);
    const bool has_throw = throw_blob.valid;
    const uint32_t disc_helena_cams = *recomp_memory_u32(MOVE_CAMERAS + 4u * HELENA);
    if (a->helena_tag_throw && disc_helena_cams != 0u)
        load_throw_camera_blob("helena_cameras.bin", &helena_blob);
    const bool has_helena_cam = helena_blob.valid;
    const uint32_t slope_count = collect_slope_cameras(slope_rows, SLOPE_CAMERA_CAP);
    if (!has_preview && !has_throw && !has_helena_cam && slope_count == 0u) goto done;

    uint32_t slope_scr_count = 0u;
    const uint32_t disc_scr_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT);
    const uint32_t disc_scr_tbl = *recomp_memory_u32(CAMERA_SCRIPTS);
    const uint32_t disc_ch0_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u);
    const uint32_t disc_ch0_tbl = *recomp_memory_u32(CAMERA_SCRIPTS + 8u);
    const uint32_t disc_ch1_n = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 16u);
    const uint32_t disc_ch1_tbl = *recomp_memory_u32(CAMERA_SCRIPTS + 16u);
    for (uint32_t pass = 0u; pass < 2u && disc_scr_tbl != 0u && disc_ch0_tbl != 0u && disc_ch1_tbl != 0u; ++pass) {
        const uint32_t lim = pass == 0u ? slope_count : slope_scr_count;
        for (uint32_t i = 0u; i < lim && slope_scr_count < SLOPE_SCRIPT_CAP; ++i) {
            uint32_t sid;
            if (pass == 0u) {
                if (christie_buf_u16(slope_rows, i * POSE_ROW + 12u) != 3u) continue;
                sid = christie_buf_u16(slope_rows, i * POSE_ROW + 14u);
            } else {
                sid = slope_clones[i].orig_alt;
            }
            if (sid >= disc_scr_n) continue;
            bool dup = false;
            for (uint32_t j = 0u; j < slope_scr_count; ++j)
                if (slope_clones[j].orig_scr == sid) { dup = true; break; }
            if (dup) continue;
            const uint32_t sp = *recomp_memory_u32(disc_scr_tbl + sid * 4u);
            uint32_t alt = UINT32_MAX, ch0 = UINT32_MAX, ch1 = UINT32_MAX, cut_t = 0u;
            const uint32_t sn = measure_slope_script(sp, &alt, &ch0, &ch1);
            if (sn == 0u || ch0 >= disc_ch0_n || ch1 >= disc_ch1_n) continue;
            const uint32_t n0 = measure_camera_stream(*recomp_memory_u32(disc_ch0_tbl + ch0 * 4u), NULL);
            const uint32_t n1 = measure_camera_stream(*recomp_memory_u32(disc_ch1_tbl + ch1 * 4u), &cut_t);
            if (n0 == 0u || n1 == 0u || cut_t == 0u) continue;
            slope_clones[slope_scr_count++] = (struct slope_clone){sid, alt, ch0, ch1, sn, n0, n1, cut_t};
        }
    }

    const uint32_t preview_count = has_preview ? 2u : 0u;
    if (has_preview || has_throw || has_helena_cam || slope_scr_count > 0u) {
        for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) {
            const uint32_t add = preview_count + (has_throw ? throw_blob.hdr[1u + t] : 0u)
                + (has_helena_cam ? helena_blob.hdr[1u + t] : 0u) + (t < 3u ? slope_scr_count : 0u);
            const uint32_t count = *recomp_memory_u32(CAMERA_SCRIPT_COUNT + 8u * t);
            const uint32_t table = *recomp_memory_u32(CAMERA_SCRIPTS + 8u * t);
            a->disc_tables[t][0] = count;
            a->disc_tables[t][1] = table;
            a->her_camera_added[t] = preview_count;
            a->her_tables[t] = recomp_runner_alloc((count + add) * 4u, 4u);
            if (a->her_tables[t] == 0u) goto done;
            memcpy(recomp_memory(a->her_tables[t], count * 4u), recomp_memory(table, count * 4u), count * 4u);
        }
    }

    if (has_preview) {
        const uint32_t copy = recomp_runner_alloc((uint32_t)sizeof scripts, 4u);
        if (copy == 0u) goto done;
        memcpy(recomp_memory(copy, sizeof scripts), scripts, sizeof scripts);
        *recomp_memory_u32(a->her_tables[0] + a->disc_tables[0][0] * 4u) = copy;
        *recomp_memory_u32(a->her_tables[0] + (a->disc_tables[0][0] + 1u) * 4u) = copy + ON_SCRIPT_SIZE;
        if (!link_streams(copy, ON_SCRIPT_SIZE, 0u) || !link_streams(copy + ON_SCRIPT_SIZE, PICKED_SCRIPT_SIZE, 1u))
            goto done;
        a->preview_cameras = true;
    }

    uint32_t base_scr = 0u;
    if (has_throw) {
        base_scr = a->disc_tables[0][0] + preview_count;
        uint32_t base_st[4];
        for (uint32_t ch = 0u; ch < 4u; ++ch) base_st[ch] = a->disc_tables[1u + ch][0] + preview_count;
        if (!install_throw_camera_scripts(&throw_blob, base_scr, base_st)) {
            ok_result = a->preview_cameras;
            goto done;
        }
    }

    uint32_t h_base_scr = 0u;
    bool helena_cam_ok = false;
    if (has_helena_cam) {
        h_base_scr = a->disc_tables[0][0] + preview_count + (has_throw ? throw_blob.hdr[1] : 0u);
        uint32_t h_base_st[4];
        for (uint32_t ch = 0u; ch < 4u; ++ch)
            h_base_st[ch] = a->disc_tables[1u + ch][0] + preview_count + (has_throw ? throw_blob.hdr[2u + ch] : 0u);
        if (install_throw_camera_scripts(&helena_blob, h_base_scr, h_base_st)) {
            uint32_t stock_rows = 0u;
            while (stock_rows < THROW_CAMERA_LIMIT &&
                   (int16_t)christie_get_u16(disc_helena_cams + stock_rows * POSE_ROW) < 2)
                ++stock_rows;
            if (stock_rows < THROW_CAMERA_LIMIT) {
                const uint32_t add_rows = helena_blob.hdr[0];
                const uint32_t list = recomp_runner_alloc((add_rows + stock_rows + 1u) * POSE_ROW, 4u);
                if (list != 0u) {
                    memcpy(recomp_memory(list, add_rows * POSE_ROW),
                           helena_blob.data + helena_blob.rows_off, add_rows * POSE_ROW);
                    bool rows_ok = true;
                    for (uint32_t i = 0u; i < add_rows; ++i) {
                        const uint32_t row = list + i * POSE_ROW;
                        if (christie_get_u16(row + 12u) == 3u) {
                            const uint16_t rel = christie_get_u16(row + 14u);
                            if (rel >= helena_blob.hdr[1]) { rows_ok = false; break; }
                            christie_put_u16(row + 14u, (uint16_t)(h_base_scr + rel));
                        }
                    }
                    if (rows_ok) {
                        memcpy(recomp_memory(list + add_rows * POSE_ROW, (stock_rows + 1u) * POSE_ROW),
                               recomp_memory(disc_helena_cams, (stock_rows + 1u) * POSE_ROW),
                               (stock_rows + 1u) * POSE_ROW);
                        a->disc_helena_move_cameras = disc_helena_cams;
                        a->helena_move_cameras = list;
                        helena_cam_ok = true;
                        for (uint32_t t = 0u; t < CAMERA_TABLES; ++t)
                            a->her_camera_added[t] += helena_blob.hdr[1u + t];
                    }
                }
            }
        }
    }

    uint32_t slope_cloned = 0u;
    if (slope_scr_count > 0u) {
        const uint32_t h_scr = helena_cam_ok ? helena_blob.hdr[1] : 0u;
        const uint32_t h_ch0 = helena_cam_ok ? helena_blob.hdr[2] : 0u;
        const uint32_t h_ch1 = helena_cam_ok ? helena_blob.hdr[3] : 0u;
        const uint32_t s_base_scr = a->disc_tables[0][0] + preview_count + (has_throw ? throw_blob.hdr[1] : 0u) + h_scr;
        const uint32_t s_base_ch0 = a->disc_tables[1][0] + preview_count + (has_throw ? throw_blob.hdr[2] : 0u) + h_ch0;
        const uint32_t s_base_ch1 = a->disc_tables[2][0] + preview_count + (has_throw ? throw_blob.hdr[3] : 0u) + h_ch1;
        uint32_t bytes = 0u;
        for (uint32_t i = 0u; i < slope_scr_count; ++i)
            bytes += slope_clones[i].scr_size + slope_clones[i].ch0_size + slope_clones[i].ch1_size;
        const uint32_t buf = s_base_scr + slope_scr_count <= 0x7fffu ? recomp_runner_alloc(bytes, 4u) : 0u;
        if (buf != 0u) {
            uint32_t cur = buf;
            for (uint32_t i = 0u; i < slope_scr_count; ++i) {
                const struct slope_clone *c = &slope_clones[i];
                const uint32_t sp = *recomp_memory_u32(a->disc_tables[0][1] + c->orig_scr * 4u);
                const uint32_t p0 = *recomp_memory_u32(a->disc_tables[1][1] + c->orig_ch0 * 4u);
                const uint32_t p1 = *recomp_memory_u32(a->disc_tables[2][1] + c->orig_ch1 * 4u);
                const uint32_t dst_sp = cur; cur += c->scr_size;
                const uint32_t dst_p0 = cur; cur += c->ch0_size;
                const uint32_t dst_p1 = cur; cur += c->ch1_size;
                memcpy(recomp_memory(dst_sp, c->scr_size), recomp_memory(sp, c->scr_size), c->scr_size);
                memcpy(recomp_memory(dst_p0, c->ch0_size), recomp_memory(p0, c->ch0_size), c->ch0_size);
                memcpy(recomp_memory(dst_p1, c->ch1_size), recomp_memory(p1, c->ch1_size), c->ch1_size);
                raise_camera_stream_y(dst_p0, c->ch0_size, c->cut_t, SLOPE_TGT_LIFT);
                raise_camera_stream_y(dst_p1, c->ch1_size, c->cut_t, SLOPE_EYE_LIFT);
                for (uint32_t x = 0u; x + 4u <= c->scr_size; ) {
                    const uint16_t op = christie_get_u16(dst_sp + x);
                    const uint16_t words = christie_get_u16(dst_sp + x + 2u);
                    if (op == SCRIPT_ALT && words == 3u) {
                        for (uint32_t j = 0u; j < slope_scr_count; ++j)
                            if (slope_clones[j].orig_scr == c->orig_alt) {
                                *recomp_memory_u32(dst_sp + x + 8u) = s_base_scr + j;
                                break;
                            }
                    } else if (op == SCRIPT_LINK && words == 3u) {
                        const uint32_t ch = *recomp_memory_u32(dst_sp + x + 4u);
                        if (ch == 0u) *recomp_memory_u32(dst_sp + x + 8u) = s_base_ch0 + i;
                        else if (ch == 1u) *recomp_memory_u32(dst_sp + x + 8u) = s_base_ch1 + i;
                    }
                    x += 4u * (uint32_t)words;
                    if (op == STREAMS) break;
                }
                *recomp_memory_u32(a->her_tables[0] + (s_base_scr + i) * 4u) = dst_sp;
                *recomp_memory_u32(a->her_tables[1] + (s_base_ch0 + i) * 4u) = dst_p0;
                *recomp_memory_u32(a->her_tables[2] + (s_base_ch1 + i) * 4u) = dst_p1;
            }
            for (uint32_t r = 0u; r < slope_count; ++r) {
                if (christie_buf_u16(slope_rows, r * POSE_ROW + 12u) != 3u) continue;
                const uint16_t scr = christie_buf_u16(slope_rows, r * POSE_ROW + 14u);
                for (uint32_t j = 0u; j < slope_scr_count; ++j)
                    if (slope_clones[j].orig_scr == scr) {
                        const uint16_t mapped = (uint16_t)(s_base_scr + j);
                        memcpy(slope_rows + r * POSE_ROW + 14u, &mapped, 2u);
                        break;
                    }
            }
            slope_cloned = slope_scr_count;
        }
    }

    if (has_throw || slope_count > 0u) {
        const uint32_t base_rows = has_throw ? throw_blob.hdr[0] : 0u;
        const uint32_t total_rows = base_rows + slope_count;
        const uint32_t list_size = (total_rows + 1u) * POSE_ROW;
        const uint32_t list = recomp_runner_alloc(list_size, 4u);
        if (list == 0u) { ok_result = a->preview_cameras || helena_cam_ok; goto done; }
        if (base_rows > 0u) {
            memcpy(recomp_memory(list, base_rows * POSE_ROW), throw_blob.data + throw_blob.rows_off, base_rows * POSE_ROW);
            for (uint32_t i = 0u; i < base_rows; ++i) {
                const uint32_t row = list + i * POSE_ROW;
                if (christie_get_u16(row + 12u) == 3u) {
                    const uint16_t rel = christie_get_u16(row + 14u);
                    if (rel >= throw_blob.hdr[1]) { ok_result = a->preview_cameras || helena_cam_ok; goto done; }
                    christie_put_u16(row + 14u, (uint16_t)(base_scr + rel));
                }
            }
        }
        if (slope_count > 0u)
            memcpy(recomp_memory(list + base_rows * POSE_ROW, slope_count * POSE_ROW),
                   slope_rows, slope_count * POSE_ROW);
        memset(recomp_memory(list + total_rows * POSE_ROW, POSE_ROW), 0, POSE_ROW);
        christie_put_u16(list + total_rows * POSE_ROW, 2u);
        *recomp_memory_u32(list + total_rows * POSE_ROW + 4u) = 0x3f800000u;
        a->move_cameras = list;
        if (has_throw)
            for (uint32_t t = 0u; t < CAMERA_TABLES; ++t) a->her_camera_added[t] += throw_blob.hdr[1u + t];
        for (uint32_t t = 0u; t < 3u; ++t) a->her_camera_added[t] += slope_cloned;
    }
    ok_result = a->preview_cameras || a->move_cameras != 0u || helena_cam_ok;
done:
    free(throw_blob.data);
    free(helena_blob.data);
    free(slope_rows);
    return ok_result;
}
