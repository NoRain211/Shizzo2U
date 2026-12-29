// SPDX-License-Identifier: GPL-3.0-or-later
#include "texture_pack.h"

#include <SDL3/SDL_error.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#endif

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static int failures;
static void expect(const char *what, bool ok)
{
    if (!ok) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

static void setDump(const char *value)
{
#ifdef _WIN32
    _putenv_s("RECOMP_TEXTURE_DUMP", value);
#else
    if (value[0] == '\0') unsetenv("RECOMP_TEXTURE_DUMP");
    else setenv("RECOMP_TEXTURE_DUMP", value, 1);
#endif
}

static void copyDump(const fs::path &root, const std::string &name)
{
    fs::create_directories(root / "textures" / "replacement");
    fs::copy_file(root / "textures" / "dumps" / name,
        root / "textures" / "replacement" / name, fs::copy_options::overwrite_existing);
}

int main()
{
    /* The four keys the other port's compiled C++ produces. */
    std::vector<uint8_t> a8(64u);
    for (size_t i = 0; i < a8.size(); ++i) a8[i] = static_cast<uint8_t>(i & 255u);
    expect("A8R8G8B8 key",
        recomp_texture_pack_key(0x06u, 4u, 4u, a8.data(), a8.size(), nullptr) == 0x90b9f6d015002a1cull);

    std::vector<uint8_t> dxt1(32u);
    for (size_t i = 0; i < dxt1.size(); ++i) dxt1[i] = static_cast<uint8_t>(i * 7u & 255u);
    expect("DXT1 key",
        recomp_texture_pack_key(0x0cu, 8u, 8u, dxt1.data(), dxt1.size(), nullptr) == 0xcbab05443ecb6f41ull);

    std::vector<uint8_t> dxt5(16u);
    for (size_t i = 0; i < dxt5.size(); ++i) dxt5[i] = static_cast<uint8_t>(255u - i);
    expect("DXT5 key",
        recomp_texture_pack_key(0x0fu, 4u, 4u, dxt5.data(), dxt5.size(), nullptr) == 0x7197e3de589eac74ull);

    std::vector<uint8_t> p8(8u);
    for (size_t i = 0; i < p8.size(); ++i) p8[i] = static_cast<uint8_t>(i);
    std::vector<uint8_t> palette(1024u);
    for (size_t i = 0; i < palette.size(); ++i) palette[i] = static_cast<uint8_t>(i * 3u & 255u);
    expect("P8 key", recomp_texture_pack_key(0x0bu, 4u, 2u, p8.data(), p8.size(), palette.data()) ==
        0x643b87b7d9d7592eull);

    /* Names */
    expect("DXT1 level 0", recomp_texture_pack_level0_bytes(0x0cu, 8u, 8u) == 32u);
    expect("P8 level 0", recomp_texture_pack_level0_bytes(0x0bu, 4u, 2u) == 8u);
    expect("A8 not packed", recomp_texture_pack_level0_bytes(0x19u, 4u, 4u) == 0u);
    expect("oversized", recomp_texture_pack_level0_bytes(0x06u, 32768u, 32768u) == 0u);
    expect("name",recomp_texture_pack_file_name(0x0cu, 256u, 256u, 0x90b9f6d015002a1cull, "png") ==
        "256x256_90b9f6d015002a1c_DXT1.png");
    expect("key in name",
        recomp_texture_pack_key_in_name("256x256_90b9f6d015002a1c_DXT1.png") == 0x90b9f6d015002a1cull);
    expect("key in extra parts",
        recomp_texture_pack_key_in_name("anim_2_DEADBEEF01234567_256x256_DXT1.dds") == 0xDEADBEEF01234567ull);
    expect("non-hex part", recomp_texture_pack_key_in_name("256x256_0123456789abcdeZ_DXT1.png") == 0u);
    expect("short part", recomp_texture_pack_key_in_name("256x256_0123456789abcde_DXT1.png") == 0u);

    /* One BC1 block: white with index 0, then transparent black from index 3. */
    /* colour0 = 0xffff > colour1 = 0, every index 0: opaque white. */
    uint8_t opaque[8] = {};
    opaque[0] = opaque[1] = 0xffu;
    std::vector<uint8_t> pixels;
    expect("BC1 decodes", recomp_texture_pack_decode_bc(opaque, sizeof opaque, 0x0cu, 4u, 4u, pixels) &&
        pixels.size() == 64u);
    bool white = pixels.size() == 64u;
    for (uint8_t byte : pixels) white = white && byte == 0xffu;
    expect("BC1 white", white);
    /* colour0 = 0 <= colour1 = 0xffff, every index 3: transparent black. */
    uint8_t clear[8] = {};
    std::memset(clear + 2, 0xff, 6u);
    expect("BC1 transparent",
        recomp_texture_pack_decode_bc(clear, sizeof clear, 0x0cu, 4u, 4u, pixels) &&
        pixels.size() == 64u);
    bool zero = pixels.size() == 64u;
    for (uint8_t byte : pixels) zero = zero && byte == 0u;
    expect("BC1 clear", zero);

    /* DDS round trip through a dump and the replacement index. */
    const fs::path root = fs::temp_directory_path() /
        fs::path("recomp_texture_pack_test_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root, error);

    setDump("dds");
    recomp_texture_pack_configure((root / "textures").u8string());

    /* DXT1 with two levels. */
    std::vector<uint8_t> chain(32u + 8u);
    for (size_t i = 0; i < chain.size(); ++i) chain[i] = static_cast<uint8_t>(i * 11u & 255u);
    const uint64_t dxt_key = recomp_texture_pack_key(0x0cu, 8u, 8u, chain.data(), 32u, nullptr);
    recomp_texture_pack_dump(dxt_key, 0x0cu, 8u, 8u, 2u, chain.data(), chain.size(), nullptr);
    recomp_texture_pack_flush_dumps();
    const std::string dxt_name = recomp_texture_pack_file_name(0x0cu, 8u, 8u, dxt_key, "dds");
    expect("DXT1 dump exists", fs::is_regular_file(root / "textures" / "dumps" / dxt_name));
    copyDump(root, dxt_name);

    /* BGRA with one level. */
    std::vector<uint8_t> bgra(2u * 2u * 4u);
    for (size_t i = 0; i < bgra.size(); ++i) bgra[i] = static_cast<uint8_t>(i);
    const uint64_t bgra_key = recomp_texture_pack_key(0x06u, 2u, 2u, bgra.data(), bgra.size(), nullptr);
    recomp_texture_pack_dump(bgra_key, 0x06u, 2u, 2u, 1u, bgra.data(), bgra.size(), nullptr);
    recomp_texture_pack_flush_dumps();
    const std::string bgra_name = recomp_texture_pack_file_name(0x06u, 2u, 2u, bgra_key, "dds");
    expect("BGRA dump exists", fs::is_regular_file(root / "textures" / "dumps" / bgra_name));
    copyDump(root, bgra_name);

    recomp_texture_pack_configure((root / "textures").u8string());
    RecompTexturePackImage image;
    expect("DXT1 replacement", recomp_texture_pack_find(dxt_key, image) &&
        image.format == RECOMP_TEXTURE_PACK_BC1 && image.width == 8u && image.height == 8u &&
        image.levels.size() == 2u && image.levels[0].pitch == 16u && image.levels[1].pitch == 8u &&
        image.levels[0].bytes == std::vector<uint8_t>(chain.begin(), chain.begin() + 32) &&
        image.levels[1].bytes == std::vector<uint8_t>(chain.begin() + 32, chain.end()));
    expect("BGRA replacement", recomp_texture_pack_find(bgra_key, image) &&
        image.format == RECOMP_TEXTURE_PACK_BGRA8 && image.levels.size() == 1u &&
        image.levels[0].bytes == bgra);
    recomp_texture_pack_reject(bgra_key);
    expect("rejected replacement", !recomp_texture_pack_find(bgra_key, image));

    /* The same through PNG, which also gets a generated host mip chain. */
    setDump("png");
    recomp_texture_pack_configure((root / "textures").u8string());
    std::vector<uint8_t> png_pixels(2u * 2u * 4u);
    for (size_t i = 0; i < png_pixels.size(); ++i) png_pixels[i] = static_cast<uint8_t>(200u - i);
    const uint64_t png_key = recomp_texture_pack_key(0x06u, 2u, 2u, png_pixels.data(),
        png_pixels.size(), nullptr);
    recomp_texture_pack_dump(png_key, 0x06u, 2u, 2u, 1u, png_pixels.data(), png_pixels.size(), nullptr);
    recomp_texture_pack_flush_dumps();
    const std::string png_name = recomp_texture_pack_file_name(0x06u, 2u, 2u, png_key, "png");
    expect("PNG dump exists", fs::is_regular_file(root / "textures" / "dumps" / png_name));
    copyDump(root, png_name);
    recomp_texture_pack_configure((root / "textures").u8string());
    expect("PNG replacement", recomp_texture_pack_find(png_key, image) &&
        image.format == RECOMP_TEXTURE_PACK_BGRA8 && image.generate_mips &&
        image.width == 2u && image.levels.size() == 1u && image.levels[0].bytes == png_pixels);

    /* Oversized PNG IHDR headers are rejected before SDL_LoadPNG decodes them.
       SDL_GetError stays empty only when the pre-decode IHDR cap rejects the
       file; falling through to SDL_LoadPNG on a 24-byte header sets an SDL error. */
    {
        const auto writeHeader = [](const fs::path &path, uint32_t w, uint32_t h) {
            auto putBe32 = [](uint8_t *p, uint32_t v) {
                p[0] = static_cast<uint8_t>(v >> 24); p[1] = static_cast<uint8_t>(v >> 16);
                p[2] = static_cast<uint8_t>(v >> 8); p[3] = static_cast<uint8_t>(v);
            };
            uint8_t bytes[24]{};
            std::memcpy(bytes, "\x89PNG\r\n\x1a\n", 8u);
            putBe32(bytes + 8u, 13u);
            std::memcpy(bytes + 12u, "IHDR", 4u);
            putBe32(bytes + 16u, w);
            putBe32(bytes + 20u, h);
            std::ofstream out(path, std::ios::binary);
            if (!out) return false;
            out.write(reinterpret_cast<const char *>(bytes), sizeof bytes);
            return static_cast<bool>(out);
        };
        const fs::path bomb_bytes = root / "bomb_bytes.png";
        const fs::path bomb_side = root / "bomb_side.png";
        expect("write oversized PNG byte header", writeHeader(bomb_bytes, 8192u, 8192u));   // 256 MiB > 64 MiB cap
        expect("write oversized PNG side header", writeHeader(bomb_side, 20000u, 1u));      // > 16384 side cap
        SDL_ClearError();
        expect("reject oversized PNG byte budget before SDL_LoadPNG",
            !recomp_texture_pack_read_png(bomb_bytes.u8string(), image) && SDL_GetError()[0] == '\0');
        SDL_ClearError();
        expect("reject oversized PNG side before SDL_LoadPNG",
            !recomp_texture_pack_read_png(bomb_side.u8string(), image) && SDL_GetError()[0] == '\0');
    }

    /* Uncompressed 32-bit X8R8G8B8 DDS (dwABitMask == 0, no DDPF_ALPHAPIXELS)
       loads and forces opaque alpha. */
    {
        auto put32 = [](uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); };
        std::vector<uint8_t> xrgb_dds(128u + 2u * 2u * 4u, 0u);
        std::memcpy(xrgb_dds.data(), "DDS ", 4u);
        put32(xrgb_dds.data() + 4u, 124u);       // dwSize
        put32(xrgb_dds.data() + 8u, 0x100fu);    // caps | height | width | pitch | pixelformat
        put32(xrgb_dds.data() + 12u, 2u);        // height
        put32(xrgb_dds.data() + 16u, 2u);        // width
        put32(xrgb_dds.data() + 20u, 8u);        // pitch
        put32(xrgb_dds.data() + 76u, 32u);       // ddspf.dwSize
        put32(xrgb_dds.data() + 80u, 0x40u);     // DDPF_RGB (no DDPF_ALPHAPIXELS)
        put32(xrgb_dds.data() + 88u, 32u);       // dwRGBBitCount
        put32(xrgb_dds.data() + 92u, 0x00ff0000u);
        put32(xrgb_dds.data() + 96u, 0x0000ff00u);
        put32(xrgb_dds.data() + 100u, 0x000000ffu);
        put32(xrgb_dds.data() + 104u, 0u);       // dwABitMask == 0
        put32(xrgb_dds.data() + 108u, 0x1000u);  // DDSCAPS_TEXTURE
        const uint32_t src_words[4] = {0x00302010u, 0x11605040u, 0x22908070u, 0x00c0b0a0u};
        uint8_t src_pixels[16];
        std::memcpy(src_pixels, src_words, sizeof src_pixels);
        std::memcpy(xrgb_dds.data() + 128u, src_pixels, sizeof src_pixels);
        const uint64_t xrgb_key = 0x1122334455667788ull;
        const fs::path xrgb_path = root / "textures" / "replacement" /
            recomp_texture_pack_file_name(0x06u, 2u, 2u, xrgb_key, "dds");
        {
            std::ofstream out(xrgb_path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(xrgb_dds.data()),
                static_cast<std::streamsize>(xrgb_dds.size()));
        }
        recomp_texture_pack_configure((root / "textures").u8string());
        std::vector<uint8_t> expected(src_pixels, src_pixels + sizeof src_pixels);
        for (size_t i = 3u; i < expected.size(); i += 4u) expected[i] = 0xffu;
        expect("X8R8G8B8 DDS replacement", recomp_texture_pack_find(xrgb_key, image) &&
            image.format == RECOMP_TEXTURE_PACK_BGRA8 && image.width == 2u && image.height == 2u &&
            image.levels.size() == 1u && image.levels[0].bytes == expected);
    }

    /* DX10 extended DDS header with BC7_UNORM (dxgiFormat = 98) and 2 mip levels. */
    {
        auto put32 = [](uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); };
        const size_t level0_bytes = 4u * 16u; /* 8x8 -> 2x2 blocks * 16B = 64B */
        const size_t level1_bytes = 1u * 16u; /* 4x4 -> 1x1 block * 16B = 16B */
        std::vector<uint8_t> bc7_dds(128u + 20u + level0_bytes + level1_bytes, 0u);
        std::memcpy(bc7_dds.data(), "DDS ", 4u);
        put32(bc7_dds.data() + 4u, 124u);
        put32(bc7_dds.data() + 8u, 0x21007u);
        put32(bc7_dds.data() + 12u, 8u);
        put32(bc7_dds.data() + 16u, 8u);
        put32(bc7_dds.data() + 28u, 2u); /* mipCount */
        put32(bc7_dds.data() + 76u, 32u);
        put32(bc7_dds.data() + 80u, 0x4u); /* DDPF_FOURCC */
        std::memcpy(bc7_dds.data() + 84u, "DX10", 4u);
        put32(bc7_dds.data() + 108u, 0x1000u);
        put32(bc7_dds.data() + 128u, 98u); /* DXGI_FORMAT_BC7_UNORM */
        put32(bc7_dds.data() + 132u, 3u);  /* D3D10_RESOURCE_DIMENSION_TEXTURE2D */
        put32(bc7_dds.data() + 140u, 1u);  /* arraySize */
        for (size_t i = 0u; i < level0_bytes + level1_bytes; ++i) {
            bc7_dds[148u + i] = static_cast<uint8_t>((i * 13u + 5u) & 0xffu);
        }
        const uint64_t bc7_key = 0x2233445566778899ull;
        const fs::path bc7_path = root / "textures" / "replacement" /
            recomp_texture_pack_file_name(0x0cu, 8u, 8u, bc7_key, "dds");
        {
            std::ofstream out(bc7_path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(bc7_dds.data()),
                static_cast<std::streamsize>(bc7_dds.size()));
        }
        recomp_texture_pack_configure((root / "textures").u8string());
        expect("BC7 DX10 DDS replacement", recomp_texture_pack_find(bc7_key, image) &&
            image.format == RECOMP_TEXTURE_PACK_BC7 && image.width == 8u && image.height == 8u &&
            image.levels.size() == 2u && image.levels[0].pitch == 32u && image.levels[1].pitch == 16u &&
            image.levels[0].bytes.size() == level0_bytes && image.levels[1].bytes.size() == level1_bytes &&
            std::memcmp(image.levels[0].bytes.data(), bc7_dds.data() + 148u, level0_bytes) == 0 &&
            std::memcmp(image.levels[1].bytes.data(), bc7_dds.data() + 148u + level0_bytes, level1_bytes) == 0);
    }

    /* Material sidecar naming, indexing, LRU cache hit, live hot reload, and single-frame dump. */
    const struct {
        const char *label;
        const char *file;
        RecompTexturePackKind kind;
    } kind_cases[] = {
        {"kind albedo", "256x256_90b9f6d015002a1c_DXT1.png", RECOMP_TEXTURE_PACK_ALBEDO},
        {"kind nrm", "256x256_90b9f6d015002a1c_DXT1_nrm.png", RECOMP_TEXTURE_PACK_NORMAL},
        {"kind normal", "256x256_90b9f6d015002a1c_DXT1_NORMAL.dds", RECOMP_TEXTURE_PACK_NORMAL},
        {"kind rough", "256x256_90b9f6d015002a1c_DXT1_rough.png", RECOMP_TEXTURE_PACK_ROUGHNESS},
        {"kind roughness", "256x256_90b9f6d015002a1c_DXT1_roughness.dds", RECOMP_TEXTURE_PACK_ROUGHNESS},
        {"kind orm", "256x256_90b9f6d015002a1c_DXT1_orm.png", RECOMP_TEXTURE_PACK_ORM},
        {"kind emissive", "256x256_90b9f6d015002a1c_DXT1_emissive.png", RECOMP_TEXTURE_PACK_EMISSIVE},
        {"kind emit", "256x256_90b9f6d015002a1c_DXT1_emit.dds", RECOMP_TEXTURE_PACK_EMISSIVE},
    };
    for (const auto &c : kind_cases)
        expect(c.label, recomp_texture_pack_kind_in_name(c.file) == c.kind);
    expect("sidecar key extraction",
        recomp_texture_pack_key_in_name("256x256_90b9f6d015002a1c_DXT1_nrm.png") == 0x90b9f6d015002a1cull);

    {
        setDump("");
        const fs::path hot_root = root / "hot_textures";
        fs::create_directories(hot_root / "replacement", error);
        recomp_texture_pack_configure(hot_root.u8string());
        const uint32_t gen0 = recomp_texture_pack_generation();
        expect("empty hot pack inactive", !recomp_texture_pack_replacing() && !recomp_texture_pack_has_sidecars());

        const auto writeDdsBgra = [](const fs::path &path, uint8_t b, uint8_t g, uint8_t r, uint8_t a) {
            auto put32 = [](uint8_t *p, uint32_t v) { std::memcpy(p, &v, 4u); };
            std::vector<uint8_t> dds(128u + 4u * 4u, 0u);
            std::memcpy(dds.data(), "DDS ", 4u);
            put32(dds.data() + 4u, 124u);
            put32(dds.data() + 8u, 0x100fu);
            put32(dds.data() + 12u, 2u);
            put32(dds.data() + 16u, 2u);
            put32(dds.data() + 20u, 8u);
            put32(dds.data() + 76u, 32u);
            put32(dds.data() + 80u, 0x41u);
            put32(dds.data() + 88u, 32u);
            put32(dds.data() + 92u, 0x00ff0000u);
            put32(dds.data() + 96u, 0x0000ff00u);
            put32(dds.data() + 100u, 0x000000ffu);
            put32(dds.data() + 104u, 0xff000000u);
            put32(dds.data() + 108u, 0x1000u);
            for (size_t i = 0u; i < 4u; ++i) {
                dds[128u + i * 4u + 0u] = b;
                dds[128u + i * 4u + 1u] = g;
                dds[128u + i * 4u + 2u] = r;
                dds[128u + i * 4u + 3u] = a;
            }
            std::ofstream out(path, std::ios::binary);
            out.write(reinterpret_cast<const char *>(dds.data()), static_cast<std::streamsize>(dds.size()));
            return static_cast<bool>(out);
        };

        /* Sidecar-only (no albedo replacement) must activate has_sidecars without colliding with albedo. */
        const uint64_t mat_key = 0xaabbccddeeff0011ull;
        const fs::path nrm_path = hot_root / "replacement" / "2x2_aabbccddeeff0011_A8R8G8B8_nrm.dds";
        const fs::path orm_path = hot_root / "replacement" / "2x2_aabbccddeeff0011_A8R8G8B8_orm.dds";
        const fs::path emit_path = hot_root / "replacement" / "2x2_aabbccddeeff0011_A8R8G8B8_emissive.dds";
        expect("write sidecar dds files",
            writeDdsBgra(nrm_path, 255u, 128u, 220u, 255u) &&
            writeDdsBgra(orm_path, 200u, 40u, 255u, 255u) &&
            writeDdsBgra(emit_path, 10u, 240u, 20u, 255u));
        recomp_texture_pack_request_reload();
        expect("consume reload request", recomp_texture_pack_consume_reload_request());
        expect("second consume is false", !recomp_texture_pack_consume_reload_request());
        expect("generation incremented", recomp_texture_pack_generation() == gen0 + 1u);
        expect("sidecar-only flags", !recomp_texture_pack_replacing() && recomp_texture_pack_has_sidecars());
        expect("albedo absent for sidecar-only", !recomp_texture_pack_find(mat_key, image));
        const uint32_t mask = recomp_texture_pack_sidecar_mask(mat_key);
        expect("sidecar mask complete",
            mask == (RECOMP_TEXTURE_SIDECAR_NORMAL | RECOMP_TEXTURE_SIDECAR_ORM | RECOMP_TEXTURE_SIDECAR_EMISSIVE));
        expect("find normal sidecar", recomp_texture_pack_find_kind(mat_key, RECOMP_TEXTURE_PACK_NORMAL, image) &&
            image.levels[0].bytes[2] == 220u);
        expect("find orm sidecar", recomp_texture_pack_find_kind(mat_key, RECOMP_TEXTURE_PACK_ORM, image) &&
            image.levels[0].bytes[1] == 40u);
        expect("find emissive sidecar", recomp_texture_pack_find_kind(mat_key, RECOMP_TEXTURE_PACK_EMISSIVE, image) &&
            image.levels[0].bytes[1] == 240u);

        /* Reject sidecar clears bit until next reload restores it. */
        recomp_texture_pack_reject_kind(mat_key, RECOMP_TEXTURE_PACK_EMISSIVE);
        expect("rejected sidecar cleared from mask",
            (recomp_texture_pack_sidecar_mask(mat_key) & RECOMP_TEXTURE_SIDECAR_EMISSIVE) == 0u);
        /* Remove emissive and modify normal, then reload. */
        fs::remove(emit_path, error);
        const auto written = fs::last_write_time(nrm_path);
        expect("rewrite normal", writeDdsBgra(nrm_path, 255u, 200u, 64u, 255u));
        fs::last_write_time(nrm_path, written, error);  // a reload reads a file again even when only its bytes changed
        expect("direct reload", recomp_texture_pack_reload());
        expect("removed emissive gone",
            (recomp_texture_pack_sidecar_mask(mat_key) & RECOMP_TEXTURE_SIDECAR_EMISSIVE) == 0u);
        expect("modified normal reloaded", recomp_texture_pack_find_kind(mat_key, RECOMP_TEXTURE_PACK_NORMAL, image) &&
            image.levels[0].bytes[2] == 64u);

        /* Single-frame async dump writes to dumps/frame-<N>/ even with RECOMP_TEXTURE_DUMP unset. */
        recomp_texture_pack_request_frame_dump();
        recomp_texture_pack_begin_frame(7u);
        expect("frame dumping active", recomp_texture_pack_frame_dumping());
        recomp_texture_pack_dump(png_key, 0x06u, 2u, 2u, 1u, png_pixels.data(), png_pixels.size(), nullptr);
        recomp_texture_pack_end_frame();
        expect("frame dumping inactive after end", !recomp_texture_pack_frame_dumping());
        recomp_texture_pack_flush_dumps();
        expect("frame-7 dump file written",
            fs::is_regular_file(hot_root / "dumps" / "frame-7" / png_name));
        // A later run can reach the same frame number; its files go beside the first.
        recomp_texture_pack_request_frame_dump();
        recomp_texture_pack_begin_frame(7u);
        recomp_texture_pack_dump(png_key, 0x06u, 2u, 2u, 1u, png_pixels.data(), png_pixels.size(), nullptr);
        recomp_texture_pack_end_frame();
        recomp_texture_pack_flush_dumps();
        expect("second frame-7 dump kept apart",
            fs::is_regular_file(hot_root / "dumps" / "frame-7-2" / png_name));
    }

    /* An unreadable subfolder: startup and reload from empty still load readable files
       (including sibling folders), but reload reports false instead of success. */
    {
        struct UnreadableDir {
            fs::path path;
            bool blocked = false;
#ifdef _WIN32
            PSECURITY_DESCRIPTOR sd = nullptr;
            PACL old_dacl = nullptr;
#endif
            explicit UnreadableDir(const fs::path &p) : path(p)
            {
                std::error_code ec;
                fs::create_directories(path, ec);
#ifdef _WIN32
                std::wstring wide = path.wstring();
                PSID everyone = nullptr;
                PACL new_dacl = nullptr;
                if (GetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                        nullptr, nullptr, &old_dacl, nullptr, &sd) == ERROR_SUCCESS &&
                    ConvertStringSidToSidW(L"S-1-1-0", &everyone)) {
                    EXPLICIT_ACCESSW ea{};
                    ea.grfAccessPermissions = FILE_LIST_DIRECTORY;
                    ea.grfAccessMode = DENY_ACCESS;
                    ea.grfInheritance = NO_INHERITANCE;
                    ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
                    ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
                    ea.Trustee.ptstrName = static_cast<LPWSTR>(everyone);
                    if (SetEntriesInAclW(1u, &ea, old_dacl, &new_dacl) == ERROR_SUCCESS) {
                        SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                            nullptr, nullptr, new_dacl, nullptr);
                        LocalFree(new_dacl);
                    }
                    LocalFree(everyone);
                }
#else
                fs::permissions(path, fs::perms::none, ec);
#endif
                std::error_code check;
                fs::directory_iterator probe(path, check);
                blocked = static_cast<bool>(check);
            }
            ~UnreadableDir()
            {
#ifdef _WIN32
                if (sd != nullptr) {
                    std::wstring wide = path.wstring();
                    SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION,
                        nullptr, nullptr, old_dacl, nullptr);
                    LocalFree(sd);
                }
#else
                std::error_code ec;
                fs::permissions(path, fs::perms::owner_all, ec);
#endif
            }
        };

        const fs::path partial_root = root / "partial_textures";
        const fs::path rep = partial_root / "replacement";
        fs::create_directories(rep, error);
        recomp_texture_pack_configure(partial_root.u8string());
        expect("partial pack starts empty", !recomp_texture_pack_replacing());

        const uint64_t early_key = 0x1020304050607080ull;
        const uint64_t late_key = 0x8070605040302010ull;
        fs::create_directories(rep / "0_early", error);
        fs::create_directories(rep / "z_late", error);
        const fs::path early_file = rep / "0_early" /
            recomp_texture_pack_file_name(0x06u, 2u, 2u, early_key, "png");
        const fs::path late_file = rep / "z_late" /
            recomp_texture_pack_file_name(0x06u, 2u, 2u, late_key, "png");
        fs::copy_file(root / "textures" / "dumps" / png_name, early_file, fs::copy_options::overwrite_existing);
        fs::copy_file(root / "textures" / "dumps" / png_name, late_file, fs::copy_options::overwrite_existing);
        {
            UnreadableDir locked(rep / "m_locked");
            if (locked.blocked) {
                expect("partial reload from empty returns false", !recomp_texture_pack_reload());
                expect("partial reload keeps readable early file",
                    recomp_texture_pack_find(early_key, image));
                expect("partial reload keeps readable sibling after locked dir",
                    recomp_texture_pack_find(late_key, image));
                // Startup configure on the same partial folder also loads readable files.
                recomp_texture_pack_configure(partial_root.u8string());
                expect("partial startup loads readable early file",
                    recomp_texture_pack_find(early_key, image));
                expect("partial startup loads readable sibling after locked dir",
                    recomp_texture_pack_find(late_key, image));
            }
        }
        // A dangling link is not an unreadable folder. Windows only creates links in developer mode.
        fs::create_symlink(rep / "gone.png", rep / "dangling.png", error);
        if (!error) expect("reload ignores a dangling link", recomp_texture_pack_reload());
        UnreadableDir locked(rep);
        if (locked.blocked) {
            const uint32_t before = recomp_texture_pack_generation();
            recomp_texture_pack_configure(partial_root.u8string());
            expect("an unreadable pack drops the old one from the caches",
                !recomp_texture_pack_replacing() && recomp_texture_pack_generation() == before + 1u);
        }
    }

    setDump("");
    recomp_texture_pack_configure("");
    fs::remove_all(root, error);
    if (failures == 0) std::printf("texture pack: all tests passed\n");
    return failures == 0 ? 0 : 1;
}
