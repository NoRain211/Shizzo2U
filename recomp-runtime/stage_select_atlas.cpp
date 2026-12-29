/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select_atlas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kStageSelectAfsEntry = 223u;
constexpr uint32_t kRawIconW = 90u;
constexpr uint32_t kRawIconH = 64u;

struct StageTexSlot {
    uint8_t tex_index;
    uint8_t y_offset; /* 0 or 64 */
};

/* Maps stage entry index (0..20 retail, 21 = Random, 22 = Miyama) to its 4:3
   square-pixel 90x64 thumbnail inside AFS entry 223's XPR0 resource table. */
constexpr StageTexSlot kSlotTable[RECOMP_STAGE_ATLAS_SLOTS] = {
    { 4u,  0u}, /*  0: The Prairie */
    {10u,  0u}, /*  1: The Crimson */
    { 4u, 64u}, /*  2: The Yozakura */
    {10u, 64u}, /*  3: The Burai Zenin */
    {11u,  0u}, /*  4: The Aerial Gardens */
    {11u, 64u}, /*  5: The DOATEC Germany */
    { 7u,  0u}, /*  6: The Koku An */
    {12u, 64u}, /*  7: The Dragon Hill */
    { 5u, 64u}, /*  8: The White Storm */
    { 9u,  0u}, /*  9: The Great Opera */
    { 8u, 64u}, /* 10: The Demon's Church */
    { 8u,  0u}, /* 11: The Shrine */
    {12u,  0u}, /* 12: The Suspension Bridge */
    { 9u, 64u}, /* 13: The Safari */
    { 6u, 64u}, /* 14: The Great Wall */
    { 5u,  0u}, /* 15: The Island */
    { 7u, 64u}, /* 16: The Dangerzone */
    {14u, 64u}, /* 17: The Cyclotron */
    {13u,  0u}, /* 18: The Downtown */
    {13u, 64u}, /* 19: The Ray House */
    {14u,  0u}, /* 20: The Aquarium */
    {26u,  0u}, /* 21: Random */
    { 6u,  0u}, /* 22: The Miyama */
};

std::mutex g_root_lock;
char g_disc_root[1024];
std::vector<uint32_t> g_custom_pictures[RECOMP_STAGE_ATLAS_CUSTOM_SLOTS];

uint32_t readU32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8u) |
           (static_cast<uint32_t>(p[2]) << 16u) |
           (static_cast<uint32_t>(p[3]) << 24u);
}

/* Morton (Z-order) swizzle coordinate mapping for power-of-two Xbox P8 textures. */
void buildMortonTables(uint32_t width, uint32_t height,
    std::vector<uint32_t> &xs, std::vector<uint32_t> &ys)
{
    std::vector<uint32_t> xbits, ybits;
    uint32_t bit = 0u, sx = 1u, sy = 1u;
    while (sx < width || sy < height) {
        if (sx < width) { xbits.push_back(bit++); sx <<= 1u; }
        if (sy < height) { ybits.push_back(bit++); sy <<= 1u; }
    }
    xs.assign(width, 0u);
    for (uint32_t x = 0u; x < width; ++x) {
        uint32_t v = 0u;
        for (size_t i = 0u; i < xbits.size(); ++i)
            if ((x >> i) & 1u) v |= (1u << xbits[i]);
        xs[x] = v;
    }
    ys.assign(height, 0u);
    for (uint32_t y = 0u; y < height; ++y) {
        uint32_t v = 0u;
        for (size_t i = 0u; i < ybits.size(); ++i)
            if ((y >> i) & 1u) v |= (1u << ybits[i]);
        ys[y] = v;
    }
}

struct DecodedTexture {
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<uint8_t> rgba;
};

struct XprResource {
    bool is_texture = false;
    uint32_t data_offset = 0u;
    uint32_t format = 0u;
    uint32_t size = 0u;
    uint32_t palette_count = 0u;
};

/* Decodes the textures kSlotTable uses; the rest stay empty, in place. */
bool decodeXprTextures(const std::vector<uint8_t> &blob,
    std::vector<DecodedTexture> &out_textures)
{
    if (blob.size() < 12u || std::memcmp(blob.data(), "XPR0", 4u) != 0) return false;
    const uint32_t header_size = readU32(blob.data() + 8u);
    if (header_size < 12u || header_size > blob.size()) return false;

    std::vector<XprResource> resources;
    size_t p = 12u;
    while (p + 12u <= header_size) {
        const uint32_t common = readU32(blob.data() + p);
        if (common == 0xFFFFFFFFu) break;
        const uint32_t kind = (common >> 16u) & 7u;
        if (kind == 4u && p + 20u <= header_size) {
            XprResource r{};
            r.is_texture = true;
            r.data_offset = readU32(blob.data() + p + 4u);
            r.format = readU32(blob.data() + p + 12u);
            r.size = readU32(blob.data() + p + 16u);
            resources.push_back(r);
            p += 20u;
            continue;
        }
        if (kind == 3u) {
            XprResource r{};
            r.is_texture = false;
            r.data_offset = readU32(blob.data() + p + 4u);
            const uint32_t shift = (common >> 30u) & 3u;
            r.palette_count = shift ? (256u >> shift) : 256u;
            resources.push_back(r);
        }
        p += 12u;
    }

    out_textures.clear();
    for (size_t i = 0u; i < resources.size(); ++i) {
        if (!resources[i].is_texture) continue;
        DecodedTexture tex{};
        const bool used = std::any_of(std::begin(kSlotTable), std::end(kSlotTable),
            [&](const StageTexSlot &slot) { return slot.tex_index == out_textures.size(); });
        const uint32_t dfmt = (resources[i].format >> 8u) & 0xFFu;
        if (!used || dfmt != 0x0Bu || resources[i].size != 0u) {
            out_textures.push_back(std::move(tex));
            continue;
        }
        /* Find nearest following palette, falling back to nearest preceding palette. */
        const XprResource *pal = nullptr;
        for (size_t j = i + 1u; j < resources.size(); ++j) {
            if (!resources[j].is_texture) { pal = &resources[j]; break; }
        }
        if (pal == nullptr) {
            for (size_t j = i; j > 0u; --j) {
                if (!resources[j - 1u].is_texture) { pal = &resources[j - 1u]; break; }
            }
        }
        if (pal == nullptr) {
            out_textures.push_back(std::move(tex));
            continue;
        }
        const uint32_t w = 1u << ((resources[i].format >> 20u) & 15u);
        const uint32_t h = 1u << ((resources[i].format >> 24u) & 15u);
        const size_t tex_off = static_cast<size_t>(header_size) + resources[i].data_offset;
        const size_t pal_off = static_cast<size_t>(header_size) + pal->data_offset;
        const size_t pixel_count = static_cast<size_t>(w) * static_cast<size_t>(h);
        if (w > 1024u || h > 1024u ||
            tex_off + pixel_count > blob.size() ||
            pal_off + static_cast<size_t>(pal->palette_count) * 4u > blob.size()) {
            out_textures.push_back(std::move(tex));
            continue;
        }

        uint8_t palette[256][4] = {};
        for (uint32_t c = 0u; c < pal->palette_count && c < 256u; ++c) {
            const uint8_t *src = blob.data() + pal_off + static_cast<size_t>(c) * 4u;
            palette[c][0] = src[2]; /* R */
            palette[c][1] = src[1]; /* G */
            palette[c][2] = src[0]; /* B */
            palette[c][3] = 255u;   /* Stage thumbnails are fully opaque */
        }

        std::vector<uint32_t> xs, ys;
        buildMortonTables(w, h, xs, ys);
        tex.width = w;
        tex.height = h;
        tex.rgba.resize(pixel_count * 4u);
        const uint8_t *texels = blob.data() + tex_off;
        for (uint32_t y = 0u; y < h; ++y) {
            for (uint32_t x = 0u; x < w; ++x) {
                const uint8_t idx = texels[ys[y] | xs[x]];
                uint8_t *dst = tex.rgba.data() + (static_cast<size_t>(y) * w + x) * 4u;
                dst[0] = palette[idx][0];
                dst[1] = palette[idx][1];
                dst[2] = palette[idx][2];
                dst[3] = palette[idx][3];
            }
        }
        out_textures.push_back(std::move(tex));
    }
    return !out_textures.empty();
}

/* Catmull-Rom cubic weight for crisp 2x thumbnail upscaling. */
float catmullRom(float t)
{
    const float a = std::fabs(t);
    if (a < 1.0f) return (1.5f * a - 2.5f) * a * a + 1.0f;
    if (a < 2.0f) return ((-0.5f * a + 2.5f) * a - 4.0f) * a + 2.0f;
    return 0.0f;
}

uint8_t clampByte(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return static_cast<uint8_t>(v + 0.5f);
}

/* Separable 2-pass Catmull-Rom 2x upscale (90x64 -> 180x128) into an atlas cell
   with 6px clamped border padding so bilinear filtering never bleeds. */
void blitSlotUpscaled(const DecodedTexture &src, uint32_t crop_y, uint8_t slot, uint8_t *atlas)
{
    const uint32_t col = slot % RECOMP_STAGE_ATLAS_COLS;
    const uint32_t row = slot / RECOMP_STAGE_ATLAS_COLS;
    const uint32_t cell_x0 = col * RECOMP_STAGE_ATLAS_CELL_W;
    const uint32_t cell_y0 = row * RECOMP_STAGE_ATLAS_CELL_H;

    /* Pass 1: Horizontal 90 -> 180 for each of the 64 source rows. */
    float horiz[kRawIconH][RECOMP_STAGE_ATLAS_ICON_W][3];
    for (uint32_t y = 0u; y < kRawIconH; ++y) {
        const uint8_t *src_row = src.rgba.data() +
            static_cast<size_t>(crop_y + y) * static_cast<size_t>(src.width) * 4u;
        for (int ix = 0; ix < RECOMP_STAGE_ATLAS_ICON_W; ++ix) {
            const float sx = (static_cast<float>(ix) + 0.5f) * 0.5f - 0.5f;
            const int x0 = static_cast<int>(std::floor(sx));
            float rgb[3] = {0.0f, 0.0f, 0.0f};
            for (int k = 0; k < 4; ++k) {
                const float w = catmullRom(sx - static_cast<float>(x0 + k - 1));
                const int cx = std::clamp(x0 + k - 1, 0, static_cast<int>(kRawIconW) - 1);
                const uint8_t *px = src_row + static_cast<size_t>(cx) * 4u;
                rgb[0] += w * static_cast<float>(px[0]);
                rgb[1] += w * static_cast<float>(px[1]);
                rgb[2] += w * static_cast<float>(px[2]);
            }
            horiz[y][ix][0] = rgb[0];
            horiz[y][ix][1] = rgb[1];
            horiz[y][ix][2] = rgb[2];
        }
    }

    /* Pass 2: Vertical 64 -> 128 directly into the padded cell interior. */
    for (int iy = 0; iy < RECOMP_STAGE_ATLAS_ICON_H; ++iy) {
        const float sy = (static_cast<float>(iy) + 0.5f) * 0.5f - 0.5f;
        const int y0 = static_cast<int>(std::floor(sy));
        float wy[4];
        int cy[4];
        for (int k = 0; k < 4; ++k) {
            wy[k] = catmullRom(sy - static_cast<float>(y0 + k - 1));
            cy[k] = std::clamp(y0 + k - 1, 0, static_cast<int>(kRawIconH) - 1);
        }
        uint8_t *dst_row = atlas +
            (static_cast<size_t>(cell_y0 + RECOMP_STAGE_ATLAS_PAD + static_cast<uint32_t>(iy)) *
             RECOMP_STAGE_ATLAS_WIDTH + static_cast<size_t>(cell_x0)) * 4u;
        for (int ix = 0; ix < RECOMP_STAGE_ATLAS_ICON_W; ++ix) {
            float rgb[3] = {0.0f, 0.0f, 0.0f};
            for (int k = 0; k < 4; ++k) {
                const float *h = horiz[cy[k]][ix];
                rgb[0] += wy[k] * h[0];
                rgb[1] += wy[k] * h[1];
                rgb[2] += wy[k] * h[2];
            }
            uint8_t *dst = dst_row + static_cast<size_t>(RECOMP_STAGE_ATLAS_PAD + ix) * 4u;
            dst[0] = clampByte(rgb[0]);
            dst[1] = clampByte(rgb[1]);
            dst[2] = clampByte(rgb[2]);
            dst[3] = 255u;
        }
        /* Clamp-pad left and right 6px borders of this row. */
        const uint8_t *left_edge = dst_row + static_cast<size_t>(RECOMP_STAGE_ATLAS_PAD) * 4u;
        const uint8_t *right_edge = dst_row +
            static_cast<size_t>(RECOMP_STAGE_ATLAS_PAD + RECOMP_STAGE_ATLAS_ICON_W - 1) * 4u;
        for (uint32_t p = 0u; p < RECOMP_STAGE_ATLAS_PAD; ++p) {
            std::memcpy(dst_row + static_cast<size_t>(p) * 4u, left_edge, 4u);
            std::memcpy(dst_row + static_cast<size_t>(RECOMP_STAGE_ATLAS_PAD +
                RECOMP_STAGE_ATLAS_ICON_W + p) * 4u, right_edge, 4u);
        }
    }

    /* Clamp-pad top and bottom 6px rows of the cell. */
    const size_t row_bytes = static_cast<size_t>(RECOMP_STAGE_ATLAS_CELL_W) * 4u;
    const uint8_t *top_row = atlas +
        (static_cast<size_t>(cell_y0 + RECOMP_STAGE_ATLAS_PAD) * RECOMP_STAGE_ATLAS_WIDTH +
         static_cast<size_t>(cell_x0)) * 4u;
    const uint8_t *bot_row = atlas +
        (static_cast<size_t>(cell_y0 + RECOMP_STAGE_ATLAS_PAD + RECOMP_STAGE_ATLAS_ICON_H - 1) *
         RECOMP_STAGE_ATLAS_WIDTH + static_cast<size_t>(cell_x0)) * 4u;
    for (uint32_t p = 0u; p < RECOMP_STAGE_ATLAS_PAD; ++p) {
        uint8_t *t_dst = atlas +
            (static_cast<size_t>(cell_y0 + p) * RECOMP_STAGE_ATLAS_WIDTH +
             static_cast<size_t>(cell_x0)) * 4u;
        uint8_t *b_dst = atlas +
            (static_cast<size_t>(cell_y0 + RECOMP_STAGE_ATLAS_PAD +
                RECOMP_STAGE_ATLAS_ICON_H + p) * RECOMP_STAGE_ATLAS_WIDTH +
             static_cast<size_t>(cell_x0)) * 4u;
        std::memcpy(t_dst, top_row, row_bytes);
        std::memcpy(b_dst, bot_row, row_bytes);
    }
}

/* A folder's entry by name in any case: an extracted disc keeps whatever case its tool wrote. */
std::filesystem::path findEntry(const std::filesystem::path &folder, const char *lower_name)
{
    std::error_code ec;
    for (std::filesystem::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
        std::string name = it->path().filename().u8string();
        for (char &c : name)
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (name == lower_name) return it->path();
    }
    return {};
}

/* Custom stages' pictures, their edges run out into the padding. */
void blitCustomPictures(uint8_t *atlas)
{
    const std::lock_guard<std::mutex> hold(g_root_lock);
    for (int i = 0; i < RECOMP_STAGE_ATLAS_CUSTOM_SLOTS; ++i) {
        if (g_custom_pictures[i].empty()) continue;
        const int slot = RECOMP_STAGE_ATLAS_SLOTS + i;
        const int x0 = slot % RECOMP_STAGE_ATLAS_COLS * RECOMP_STAGE_ATLAS_CELL_W;
        const int y0 = slot / RECOMP_STAGE_ATLAS_COLS * RECOMP_STAGE_ATLAS_CELL_H;
        for (int y = 0; y < RECOMP_STAGE_ATLAS_CELL_H; ++y)
            for (int x = 0; x < RECOMP_STAGE_ATLAS_CELL_W; ++x) {
                const int sx = std::clamp(x - RECOMP_STAGE_ATLAS_PAD, 0, RECOMP_STAGE_ATLAS_ICON_W - 1);
                const int sy = std::clamp(y - RECOMP_STAGE_ATLAS_PAD, 0, RECOMP_STAGE_ATLAS_ICON_H - 1);
                const uint32_t p = g_custom_pictures[i][static_cast<size_t>(sy * RECOMP_STAGE_ATLAS_ICON_W + sx)];
                uint8_t *out = atlas + (static_cast<size_t>(y0 + y) * RECOMP_STAGE_ATLAS_WIDTH + x0 + x) * 4u;
                out[0] = static_cast<uint8_t>(p >> 16u);
                out[1] = static_cast<uint8_t>(p >> 8u);
                out[2] = static_cast<uint8_t>(p);
                out[3] = 255u;
            }
    }
}

std::filesystem::path resolveDataHddAfs(const std::string &disc_root)
{
    const std::filesystem::path folder = findEntry(std::filesystem::u8path(disc_root), "doa2");
    return folder.empty() ? folder : findEntry(folder, "datahdd.afs");
}

}  // namespace

void recomp_stage_select_atlas_set_disc_root(const char *disc_root)
{
    const std::lock_guard<std::mutex> hold(g_root_lock);
    if (disc_root == nullptr) {
        g_disc_root[0] = '\0';
    } else {
        std::snprintf(g_disc_root, sizeof g_disc_root, "%s", disc_root);
    }
}

void recomp_stage_select_atlas_set_picture(uint8_t slot, const uint32_t *argb)
{
    const unsigned custom = slot - static_cast<unsigned>(RECOMP_STAGE_ATLAS_SLOTS);
    if (custom >= RECOMP_STAGE_ATLAS_CUSTOM_SLOTS || argb == nullptr) return;
    const std::lock_guard<std::mutex> hold(g_root_lock);
    g_custom_pictures[custom].assign(argb, argb + RECOMP_STAGE_ATLAS_ICON_W * RECOMP_STAGE_ATLAS_ICON_H);
}

bool recomp_stage_select_atlas_build_from_afs(const char *afs_path, uint8_t *rgba_out, size_t rgba_size)
{
    const size_t needed = static_cast<size_t>(RECOMP_STAGE_ATLAS_WIDTH) *
                          static_cast<size_t>(RECOMP_STAGE_ATLAS_HEIGHT) * 4u;
    if (afs_path == nullptr || afs_path[0] == '\0' || rgba_out == nullptr || rgba_size < needed)
        return false;

    std::ifstream in(std::filesystem::u8path(afs_path), std::ios::binary);
    if (!in) return false;

    uint8_t afs_hdr[8] = {};
    if (!in.read(reinterpret_cast<char *>(afs_hdr), 8)) return false;
    if (std::memcmp(afs_hdr, "AFS\0", 4u) != 0) return false;
    const uint32_t entry_count = readU32(afs_hdr + 4u);
    if (entry_count <= kStageSelectAfsEntry) return false;

    in.seekg(static_cast<std::streamoff>(8u + kStageSelectAfsEntry * 8u));
    uint8_t toc_entry[8] = {};
    if (!in.read(reinterpret_cast<char *>(toc_entry), 8)) return false;
    const uint32_t offset = readU32(toc_entry);
    const uint32_t size = readU32(toc_entry + 4u);
    if (size < 12u || size > 16u * 1024u * 1024u) return false;

    std::vector<uint8_t> blob(size);
    in.seekg(static_cast<std::streamoff>(offset));
    if (!in.read(reinterpret_cast<char *>(blob.data()), static_cast<std::streamsize>(size)))
        return false;

    std::vector<DecodedTexture> textures;
    if (!decodeXprTextures(blob, textures)) return false;

    std::memset(rgba_out, 0, needed);
    for (uint8_t slot = 0u; slot < RECOMP_STAGE_ATLAS_SLOTS; ++slot) {
        const StageTexSlot &spec = kSlotTable[slot];
        if (spec.tex_index >= textures.size()) return false;
        const DecodedTexture &tex = textures[spec.tex_index];
        if (tex.rgba.empty() || tex.width < kRawIconW ||
            tex.height < static_cast<uint32_t>(spec.y_offset) + kRawIconH) {
            return false;
        }
        blitSlotUpscaled(tex, spec.y_offset, slot, rgba_out);
    }
    blitCustomPictures(rgba_out);
    return true;
}

bool recomp_stage_select_atlas_build_rgba(uint8_t *rgba_out, size_t rgba_size)
{
    std::string root;
    {
        const std::lock_guard<std::mutex> hold(g_root_lock);
        root = g_disc_root;
    }
    if (root.empty()) return false;

    const std::filesystem::path afs = resolveDataHddAfs(root);
    if (afs.empty()) return false;
    const std::string utf8 = afs.u8string();
    return recomp_stage_select_atlas_build_from_afs(utf8.c_str(), rgba_out, rgba_size);
}

RecompStageAtlasUv recomp_stage_select_atlas_uv(uint8_t slot)
{
    if (slot >= RECOMP_STAGE_ATLAS_SLOTS) {
        const unsigned custom = slot - static_cast<unsigned>(RECOMP_STAGE_ATLAS_SLOTS);
        const std::lock_guard<std::mutex> hold(g_root_lock);
        if (custom >= RECOMP_STAGE_ATLAS_CUSTOM_SLOTS || g_custom_pictures[custom].empty()) slot = 21u; /* Random */
    }
    const uint32_t col = slot % RECOMP_STAGE_ATLAS_COLS;
    const uint32_t row = slot / RECOMP_STAGE_ATLAS_COLS;
    const float x0 = static_cast<float>(col * RECOMP_STAGE_ATLAS_CELL_W + RECOMP_STAGE_ATLAS_PAD) + 0.5f;
    const float y0 = static_cast<float>(row * RECOMP_STAGE_ATLAS_CELL_H + RECOMP_STAGE_ATLAS_PAD) + 0.5f;
    const float x1 = x0 + static_cast<float>(RECOMP_STAGE_ATLAS_ICON_W) - 1.0f;
    const float y1 = y0 + static_cast<float>(RECOMP_STAGE_ATLAS_ICON_H) - 1.0f;
    return {
        x0 / static_cast<float>(RECOMP_STAGE_ATLAS_WIDTH),
        y0 / static_cast<float>(RECOMP_STAGE_ATLAS_HEIGHT),
        x1 / static_cast<float>(RECOMP_STAGE_ATLAS_WIDTH),
        y1 / static_cast<float>(RECOMP_STAGE_ATLAS_HEIGHT),
    };
}
