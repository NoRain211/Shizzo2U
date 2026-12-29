/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "stage_select_atlas.h"

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace {

void writeU32(std::vector<uint8_t> &buf, size_t off, uint32_t v)
{
    buf[off + 0] = static_cast<uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<uint8_t>((v >> 8u) & 0xFFu);
    buf[off + 2] = static_cast<uint8_t>((v >> 16u) & 0xFFu);
    buf[off + 3] = static_cast<uint8_t>((v >> 24u) & 0xFFu);
}

uint32_t mortonIndex(uint32_t x, uint32_t y, uint32_t w, uint32_t h)
{
    uint32_t bit = 0u, sx = 1u, sy = 1u, out = 0u, xi = 0u, yi = 0u;
    while (sx < w || sy < h) {
        if (sx < w) {
            if ((x >> xi) & 1u) out |= (1u << bit);
            ++xi; ++bit; sx <<= 1u;
        }
        if (sy < h) {
            if ((y >> yi) & 1u) out |= (1u << bit);
            ++yi; ++bit; sy <<= 1u;
        }
    }
    return out;
}

/* Builds a minimal synthetic AFS archive whose entry 223 is an XPR0 containing
   27 P8 textures (0..25 at 128x128, 26 at 128x64) with distinct solid colors
   for the top (y=0..63) and bottom (y=64..127) crops of each texture. */
std::vector<uint8_t> buildSyntheticAfs()
{
    constexpr uint32_t kNumTextures = 27u;
    constexpr uint32_t kHeaderSize = 0x800u;
    /* XPR0 header: 12-byte magic + 27 * 20-byte texture descriptors + 1 * 12-byte palette + sentinel. */
    std::vector<uint8_t> xpr(kHeaderSize, 0u);
    std::memcpy(xpr.data(), "XPR0", 4u);
    writeU32(xpr, 8u, kHeaderSize);

    std::vector<uint8_t> data;
    size_t p = 12u;
    for (uint32_t t = 0u; t < kNumTextures; ++t) {
        const uint32_t w = 128u;
        const uint32_t h = (t == 26u) ? 64u : 128u;
        const uint32_t w_log = 7u;
        const uint32_t h_log = (t == 26u) ? 6u : 7u;
        const uint32_t data_off = static_cast<uint32_t>(data.size());

        writeU32(xpr, p + 0u, (4u << 16u)); /* kind 4 = texture */
        writeU32(xpr, p + 4u, data_off);
        writeU32(xpr, p + 12u, (0x0Bu << 8u) | (w_log << 20u) | (h_log << 24u));
        writeU32(xpr, p + 16u, 0u);
        p += 20u;

        std::vector<uint8_t> tex(w * h, 0u);
        for (uint32_t y = 0u; y < h; ++y) {
            const uint8_t pal_idx = static_cast<uint8_t>((t * 2u + (y >= 64u ? 1u : 0u)) & 0xFFu);
            for (uint32_t x = 0u; x < w; ++x)
                tex[mortonIndex(x, y, w, h)] = pal_idx;
        }
        data.insert(data.end(), tex.begin(), tex.end());
    }

    /* Shared 256-entry BGRA palette where index `c` maps to R=c*4, G=255-c*3, B=(c*7)&255. */
    const uint32_t pal_off = static_cast<uint32_t>(data.size());
    writeU32(xpr, p + 0u, (3u << 16u)); /* kind 3 = palette (256 colors) */
    writeU32(xpr, p + 4u, pal_off);
    p += 12u;
    writeU32(xpr, p, 0xFFFFFFFFu);

    for (uint32_t c = 0u; c < 256u; ++c) {
        const uint8_t r = static_cast<uint8_t>((c * 4u) & 0xFFu);
        const uint8_t g = static_cast<uint8_t>((255u - c * 3u) & 0xFFu);
        const uint8_t b = static_cast<uint8_t>((c * 7u) & 0xFFu);
        data.push_back(b);
        data.push_back(g);
        data.push_back(r);
        data.push_back(255u);
    }

    writeU32(xpr, 4u, static_cast<uint32_t>(kHeaderSize + data.size()));
    xpr.insert(xpr.end(), data.begin(), data.end());

    /* Wrap in an AFS with 224 entries where entry 223 points to `xpr`. */
    constexpr uint32_t kEntries = 224u;
    constexpr uint32_t kDataStart = 0x1000u;
    std::vector<uint8_t> afs(kDataStart, 0u);
    std::memcpy(afs.data(), "AFS\0", 4u);
    writeU32(afs, 4u, kEntries);
    writeU32(afs, 8u + 223u * 8u, kDataStart);
    writeU32(afs, 8u + 223u * 8u + 4u, static_cast<uint32_t>(xpr.size()));
    afs.insert(afs.end(), xpr.begin(), xpr.end());
    return afs;
}

}  // namespace

int main()
{
    std::random_device random;
    const auto disc = std::filesystem::temp_directory_path() /
        ("recomp_stage_select_atlas_" + std::to_string(random()) + std::to_string(random()));
    if (!std::filesystem::create_directory(disc)) {
        std::fprintf(stderr, "FAIL stage atlas: temporary folder already exists\n");
        return 1;
    }
    const auto tmp = disc / "test.afs";
    const auto afs = buildSyntheticAfs();
    {
        std::ofstream out(tmp, std::ios::binary);
        out.write(reinterpret_cast<const char *>(afs.data()), static_cast<std::streamsize>(afs.size()));
    }

    const size_t bytes = static_cast<size_t>(RECOMP_STAGE_ATLAS_WIDTH) *
                         static_cast<size_t>(RECOMP_STAGE_ATLAS_HEIGHT) * 4u;
    std::vector<uint8_t> rgba(bytes, 0u);
    std::vector<uint32_t> picture(RECOMP_STAGE_ATLAS_ICON_W * RECOMP_STAGE_ATLAS_ICON_H, 0xff102030u);
    recomp_stage_select_atlas_set_picture(23u, picture.data());
    const bool ok = recomp_stage_select_atlas_build_from_afs(tmp.u8string().c_str(), rgba.data(), rgba.size());
    /* The disc folder's own case does not matter, on any filesystem. */
    std::error_code ec;
    std::filesystem::create_directory(disc / "Doa2");
    std::filesystem::rename(tmp, disc / "Doa2" / "DataHdd.Afs");
    recomp_stage_select_atlas_set_disc_root(disc.u8string().c_str());
    std::vector<uint8_t> found(bytes, 0u);
    const bool any_case = recomp_stage_select_atlas_build_rgba(found.data(), found.size()) && found == rgba;
    std::filesystem::remove_all(disc, ec);
    if (!any_case) {
        std::fprintf(stderr, "FAIL stage atlas: mixed-case disc folder not found\n");
        return 1;
    }

    if (!ok) {
        std::fprintf(stderr, "FAIL stage atlas: build_from_afs failed\n");
        return 1;
    }

    /* Verify slot 0 (tex 4, y=0 -> palette index 8) and slot 21 (Random: tex 26, y=0 -> palette index 52)
       and slot 22 (Miyama: tex 6, y=0 -> palette index 12) decoded to exact RGB values including padding. */
    struct Check { uint8_t slot; uint32_t pal_idx; };
    const Check checks[] = {{0u, 8u}, {2u, 9u}, {21u, 52u}, {22u, 12u}};
    for (const Check &ck : checks) {
        const RecompStageAtlasUv uv = recomp_stage_select_atlas_uv(ck.slot);
        if (!(uv.u0 >= 0.0f && uv.u0 < uv.u1 && uv.u1 <= 1.0f &&
              uv.v0 >= 0.0f && uv.v0 < uv.v1 && uv.v1 <= 1.0f)) {
            std::fprintf(stderr, "FAIL stage atlas: invalid UV for slot %u\n", ck.slot);
            return 1;
        }
        const uint32_t cx = static_cast<uint32_t>(0.5f * (uv.u0 + uv.u1) * RECOMP_STAGE_ATLAS_WIDTH);
        const uint32_t cy = static_cast<uint32_t>(0.5f * (uv.v0 + uv.v1) * RECOMP_STAGE_ATLAS_HEIGHT);
        const size_t off = (static_cast<size_t>(cy) * RECOMP_STAGE_ATLAS_WIDTH + cx) * 4u;
        const uint8_t want_r = static_cast<uint8_t>((ck.pal_idx * 4u) & 0xFFu);
        const uint8_t want_g = static_cast<uint8_t>((255u - ck.pal_idx * 3u) & 0xFFu);
        const uint8_t want_b = static_cast<uint8_t>((ck.pal_idx * 7u) & 0xFFu);
        if (rgba[off + 0u] != want_r || rgba[off + 1u] != want_g ||
            rgba[off + 2u] != want_b || rgba[off + 3u] != 255u) {
            std::fprintf(stderr, "FAIL stage atlas: slot %u got (%u,%u,%u,%u) want (%u,%u,%u,255)\n",
                ck.slot, rgba[off], rgba[off + 1], rgba[off + 2], rgba[off + 3],
                want_r, want_g, want_b);
            return 1;
        }
    }

    /* A custom stage's slot shows Random's picture until it has its own. */
    const auto same = [](uint8_t a, uint8_t b) {
        const RecompStageAtlasUv x = recomp_stage_select_atlas_uv(a), y = recomp_stage_select_atlas_uv(b);
        return x.u0 == y.u0 && x.v0 == y.v0;
    };
    const size_t cell = (static_cast<size_t>(23 / RECOMP_STAGE_ATLAS_COLS * RECOMP_STAGE_ATLAS_CELL_H) *
        RECOMP_STAGE_ATLAS_WIDTH + 23 % RECOMP_STAGE_ATLAS_COLS * RECOMP_STAGE_ATLAS_CELL_W) * 4u;
    const bool drawn = rgba[cell] == 0x10u && rgba[cell + 1u] == 0x20u && rgba[cell + 2u] == 0x30u &&
        rgba[cell + 3u] == 255u;
    const bool fallback = same(30u, 21u);
    recomp_stage_select_atlas_set_picture(30u, picture.data());
    if (!fallback || same(30u, 21u) || !same(29u, 21u) || !same(31u, 21u) || !drawn || same(23u, 21u)) {
        std::fprintf(stderr, "FAIL stage atlas: custom stage picture\n");
        return 1;
    }

    std::puts("stage select atlas: ok");
    return 0;
}
