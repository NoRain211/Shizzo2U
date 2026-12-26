/* SPDX-License-Identifier: GPL-3.0-or-later */
/* costume_picture.cpp through its public calls, over made-up model files. */
#include "costume_picture.h"

#include "christie.h"
#include "costume_menu.h"
#include "extra_costumes.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runtime.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <thread>
#include <vector>

RecompRuntime recomp_runtime;
uint8_t *recomp_fast_ram;
const char *recomp_disc_root_path;

namespace {

using File = std::vector<uint8_t>;
using Rgba = std::vector<uint8_t>;

std::vector<uint8_t> guest(0x00800000u);
std::string xprPath, catPath;
unsigned nextCostume;

void check(bool condition, const char *what)
{
    if (condition) return;
    std::fprintf(stderr, "FAIL %s\n", what);
    std::_Exit(1); /* the worker may be running */
}

template <typename T> void put(File &file, size_t at, T value)
{
    if (file.size() < at + sizeof value) file.resize(at + sizeof value);
    std::memcpy(&file[at], &value, sizeof value);
}

void save(const std::string &path, const File &file)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
    check(out.good(), "write a test file");
}

/* Two squares facing the camera: object 0 is 0.8 m wide with a 2x2 texture,
   object 1 is 0.2 m wide, untextured and 0.1 m in front of it. */
File makeXpr()
{
    File f;
    put(f, 0u, 0x30525058u);
    put(f, 12u, 0x00040001u); /* the texture's record: 2x2 A8R8G8B8 */
    put(f, 24u, 0x01100600u);
    put(f, 28u, 0u);
    const uint32_t mdl = 40u;
    put(f, 32u, 0x80000000u);
    put(f, mdl, 0x004c444du);
    put(f, mdl + 4u, 2u);
    uint32_t end = mdl + 0x20u;
    for (uint32_t o = 0u; o < 2u; ++o) {
        const uint32_t at = end, material = at + 0xa0u;
        put(f, mdl + 0x14u + 4u * o, at);
        put(f, at, 0x004a424fu);
        put(f, at + 8u, 4u);
        put(f, material, 0x80000000u);
        put(f, material + 4u, 0x90u);
        for (uint32_t k = 0u; k < 3u; ++k) put(f, material + 0x20u + 4u * (12u + k), 1.0f); /* emissive white */
        put(f, material + 0x64u, 1u);
        put(f, material + 0x70u, o == 0u ? 0u : 0x888u);
        put(f, material + 0x80u, 32u);
        put(f, material + 0x88u, 2u);
        end = material + 0x90u;
    }
    put(f, 36u, end - mdl);
    for (uint32_t o = 0u; o < 2u; ++o) {
        const uint32_t at = o == 0u ? mdl + 0x20u : mdl + 0x20u + 0x130u;
        const float half = o == 0u ? 0.4f : 0.1f;
        put(f, at + 0x20u, 4u);
        put(f, at + 0x24u, static_cast<uint32_t>(f.size()));
        for (unsigned i = 0u; i < 4u; ++i) {
            const float u = static_cast<float>(i & 1u), v = static_cast<float>(i >> 1);
            for (const float value : {(u * 2.0f - 1.0f) * half, (1.0f - v * 2.0f) * half, 0.1f * static_cast<float>(o),
                     0.0f, 0.0f, 1.0f, u, v}) put(f, f.size(), value);
        }
        put(f, at + 0x28u, 4u);
        put(f, at + 0x2cu, static_cast<uint32_t>(f.size()));
        for (uint16_t i = 0u; i < 4u; ++i) put(f, f.size(), i);
    }
    put(f, 8u, static_cast<uint32_t>(f.size()));
    for (const uint32_t argb : {0xffff0000u, 0xff0000ffu, 0xffffff00u, 0xffff00ffu}) put(f, f.size(), argb);
    put(f, 4u, static_cast<uint32_t>(f.size()));
    return f;
}

/* Both objects on the hips, the front one drawn first. */
File makeCat()
{
    File f(52u);
    put(f, 0u, 0x20u);
    put(f, 8u, 40u);
    put(f, 16u, 48u);
    put(f, 20u, 12u);
    put(f, 24u, 1u);
    const uint8_t list[] = {1u, 2u, 1u, 1u, 2u, 0u, 0u};
    std::memcpy(&f[32], list, sizeof list);
    put(f, 40u, 0xffu);
    return f;
}

void scramble(File &file, size_t start)
{
    constexpr uint32_t seed = 1234u;
    std::mt19937 stream(seed);
    uint32_t word;
    for (size_t at = start; at + 4u <= file.size(); at += 4u) {
        std::memcpy(&word, &file[at], 4u);
        put(file, at, word ^ (static_cast<uint32_t>(stream()) + 0x31415926u));
    }
    std::memcpy(&word, file.data(), 4u);
    put(file, 0u, word ^ seed);
}

void makeGuest()
{
    constexpr uint32_t skeleton = 0x1000u, colours = 0x2000u, pairs = 0x3000u;
    const struct { unsigned bone; float x, y; } bones[] = {{0, 0.0f, 0.3f}, {1, 0.0f, 0.3f}, {6, 0.1f, -0.1f},
        {7, 0.0f, -0.4f}, {3, 0.0f, -0.4f}, {8, 0.15f, 0.2f}, {14, -0.15f, 0.2f}};
    for (const auto &b : bones) {
        put(guest, skeleton + b.bone * 16u, b.x);
        put(guest, skeleton + b.bone * 16u + 4u, b.y);
    }
    for (uint32_t c = 0u; c < 25u; ++c) {
        put(guest, 0x006978e0u + 4u * c, skeleton);
        put(guest, 0x0064c9c0u + 4u * c, colours);
        put(guest, 0x00693b54u + 8u * c, pairs);
    }
    guest[0x003c2e98u] = 0xffu;
    guest[colours] = 1u; /* object 1, material 0: green */
    put(guest, colours + 8u, uint16_t{1});
    put(guest, colours + 12u + 13u * 4u, 1.0f);
    guest[colours + 80u] = 0xffu;
    put(guest, pairs, 1u | 2u << 16); /* raw ID 0: archive entries 0 and 1 */
    put(guest, 0x0069f120u + 4u * 2u + 2u, uint16_t{1});
}

/* A costume nothing has asked for yet; every one reads the same two files. */
uint32_t newKey()
{
    const unsigned n = nextCostume++;
    check(n < 25u * RECOMP_EXTRA_COSTUME_SLOTS, "costumes left to use");
    return recomp_costume_picture_costume_key(static_cast<uint8_t>(n / RECOMP_EXTRA_COSTUME_SLOTS),
        static_cast<uint8_t>(RECOMP_EXTRA_COSTUME_FIRST + n % RECOMP_EXTRA_COSTUME_SLOTS));
}

RecompCostumePictureState draw(uint32_t key, Rgba *out = nullptr)
{
    Rgba rgba(RECOMP_COSTUME_PICTURE_BYTES);
    recomp_costume_picture_want(0u, &key, 1u);
    for (int i = 0; i < 30000; ++i) {
        const RecompCostumePictureState state = recomp_costume_picture_copy(key, rgba.data());
        if (state != RECOMP_COSTUME_PICTURE_PENDING) {
            if (out != nullptr) *out = rgba;
            return state;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    check(false, "a picture within 30 seconds");
    return RECOMP_COSTUME_PICTURE_PENDING;
}

uint32_t pixel(const Rgba &rgba, unsigned x, unsigned y)
{
    const uint8_t *p = &rgba[(y * RECOMP_COSTUME_PICTURE_WIDTH + x) * 4u];
    return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3];
}

} // namespace

extern "C" {
uint8_t *recomp_memory(uint32_t address, size_t width)
{
    check(address <= guest.size() && width <= guest.size() - address, "guest read in bounds");
    return &guest[address];
}
uint32_t *recomp_memory_u32_checked(uint32_t address)
{
    return reinterpret_cast<uint32_t *>(recomp_memory(address, 4u));
}
const char *recomp_extra_costume_stem(unsigned, unsigned) { return "made-up"; }
bool recomp_christie_costume_file(uint16_t, char *, size_t) { return false; }
const char *recomp_mod_replacement(const char *key)
{
    return (std::strstr(key, ".xpr") != nullptr ? xprPath : catPath).c_str();
}
const RecompModOverlay *recomp_mod_overlay(const char *, uint64_t) { return nullptr; }
bool recomp_mod_overlay_read(const RecompModOverlay *, RecompModBaseRead, void *, uint64_t, void *, uint32_t, uint32_t *)
{
    return false;
}
const char *recomp_mod_overlay_big_xpr_at(const RecompModOverlay *, uint64_t, bool *) { return nullptr; }
bool recomp_costume_menu_open_source(RecompSuitPack **pack, RecompSuitDisc **disc)
{
    *pack = nullptr;
    *disc = nullptr;
    return false;
}
}

int main()
{
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / ("recomp-costume-picture-" + std::to_string(std::random_device{}()));
    fs::create_directories(root / "DOA2");
    const std::string disc = root.string();
    recomp_disc_root_path = disc.c_str();
    xprPath = (root / "a.xpr").string();
    catPath = (root / "a.cat").string();
    makeGuest();
    const File xpr = makeXpr(), cat = makeCat();
    save(xprPath, xpr);
    save(catPath, cat);

    recomp_costume_picture_shutdown(); /* never started */
    recomp_costume_picture_want(0u, nullptr, 0u);

    Rgba picture;
    const uint32_t first = newKey();
    check(recomp_costume_picture_copy(first, picture.data()) == RECOMP_COSTUME_PICTURE_PENDING, "nothing drawn unasked");
    check(draw(first, &picture) == RECOMP_COSTUME_PICTURE_READY, "a costume is drawn");
    /* 112 pixels a metre, the hips at (64, 111). */
    check(pixel(picture, 30u, 80u) == 0xff0000ffu && pixel(picture, 98u, 80u) == 0x0000ffffu &&
        pixel(picture, 30u, 140u) == 0xffff00ffu && pixel(picture, 98u, 140u) == 0xff00ffffu, "the texture is upright and not mirrored");
    check(pixel(picture, 64u, 111u) == 0x00ff00ffu, "the nearer square hides the other, in the fighter's own colour");
    check(pixel(picture, 10u, 111u) == 0u && pixel(picture, 64u, 40u) == 0u && pixel(picture, 64u, 180u) == 0u,
        "the background is clear");

    Rgba same;
    File coded = xpr, codedCat = cat;
    scramble(coded, 12u);
    scramble(codedCat, 20u);
    File archive(2048u);
    put(archive, 0u, 0x00534641u);
    put(archive, 4u, 2u);
    for (const File *file : {&coded, &codedCat}) {
        const size_t entry = file == &coded ? 8u : 16u;
        put(archive, entry, static_cast<uint32_t>(archive.size()));
        put(archive, entry + 4u, static_cast<uint32_t>(file->size()));
        archive.insert(archive.end(), file->begin(), file->end());
    }
    save((root / "DOA2" / "datadvd.afs").string(), archive);
    check(draw(recomp_costume_picture_costume_key(5u, 0u), &same) == RECOMP_COSTUME_PICTURE_READY && same == picture,
        "a scrambled costume in the disc's archive");

    check(draw(recomp_costume_picture_suit_key(5u, 0u)) == RECOMP_COSTUME_PICTURE_FAILED, "a suit without its disc");
    check(draw(recomp_costume_picture_costume_key(63u, 80u)) == RECOMP_COSTUME_PICTURE_FAILED, "no such fighter");

    /* Damaged files: a failure or some picture, never a crash. */
    for (const bool model : {true, false}) {
        const File &whole = model ? xpr : cat;
        const std::string &path = model ? xprPath : catPath;
        const size_t header = 48u;
        for (size_t size = 0u; size < whole.size(); size += size < header ? 4u : 64u) {
            save(path, File(whole.begin(), whole.begin() + static_cast<ptrdiff_t>(size)));
            check(draw(newKey()) == RECOMP_COSTUME_PICTURE_FAILED, "a cut file fails");
        }
        for (size_t at = 0u; at + 4u <= whole.size(); at += 4u)
            for (const uint32_t value : {0xffffffffu, 0x00010000u}) {
                File damaged = whole;
                put(damaged, at, value);
                save(path, damaged);
                draw(newKey());
            }
        save(path, whole);
    }
    check(recomp_costume_picture_copy(first, picture.data()) == RECOMP_COSTUME_PICTURE_PENDING, "the oldest pictures are dropped");

    /* A new list replaces the old one's undrawn pictures. */
    uint32_t keys[RECOMP_COSTUME_PICTURE_WANTED];
    for (uint32_t &key : keys) key = newKey();
    recomp_costume_picture_want(0u, keys, RECOMP_COSTUME_PICTURE_WANTED);
    check(draw(newKey()) == RECOMP_COSTUME_PICTURE_READY, "the new list is drawn");
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    check(recomp_costume_picture_copy(keys[RECOMP_COSTUME_PICTURE_WANTED - 1u], picture.data()) == RECOMP_COSTUME_PICTURE_PENDING,
        "pictures scrolled past are not drawn");

    recomp_costume_picture_want(1u, keys, RECOMP_COSTUME_PICTURE_WANTED);
    recomp_costume_picture_shutdown(); /* while busy */
    recomp_costume_picture_shutdown();
    check(draw(newKey()) == RECOMP_COSTUME_PICTURE_READY, "asking again starts the thread again");
    recomp_costume_picture_shutdown();
    fs::remove_all(root);
    std::puts("costume picture tests passed");
    return 0;
}
