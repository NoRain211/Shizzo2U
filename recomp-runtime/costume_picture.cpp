/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "costume_picture.h"

#include "big_xpr.h"
#include "christie.h"
#include "costume_accessory.h"
#include "costume_menu.h"
#include "costume_pose.h"
#include "d3d_draw_model.h"
#include "d3d_texture_model.h"
#include "extra_costumes.h"
#include "kernel_abi.h"
#include "mod_loader.h"
#include "runtime.h"
#include "texture_pack.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

/* Verified DOA2U guest addresses (/DOA2.xbe). */
enum : uint32_t {
    SKELETONS = 0x006978e0u,         /* u32 per character: 24 bone offsets from the parent, vec4 */
    FILE_PAIRS = 0x00693b54u,        /* stride 8: u16 {xpr, cat} file IDs per raw costume ID */
    DISC_FILES = 0x0069f120u,        /* per file ID: u8 AFS partition, u8, u16 entry */
    GAME_MATERIALS = 0x003c2e98u,    /* material overrides for every fighter */
    FIGHTER_MATERIALS = 0x0064c9c0u, /* u32 per character: her own list, or 0 */
    CHARACTERS = 25u,
};
constexpr uint32_t kDiscFileCount = 0x400u;
constexpr uint32_t kMaterialRecord = 80u, kMaterialRecords = 64u;
constexpr uint32_t kSkeletonBones = 24u, kBones = RECOMP_COSTUME_DOAX_BONES;

constexpr size_t kMaxXpr = size_t{RECOMP_BIG_XPR_SLOT_BYTES} + RECOMP_BIG_XPR_MAX_DATA;
constexpr size_t kMaxCat = 0xc0000u;
constexpr uint32_t kMaxObjects = 256u;
/* A bad file's records can overlap, so its size alone does not bound these. */
constexpr size_t kMaxTriangles = 1u << 20, kMaxTexels = 1u << 25, kMaxVertices = 1u << 20, kMaxDraws = 1u << 14;
constexpr size_t kMaxSamples = 1u << 28; /* tested, all triangles together: about a second */

constexpr size_t kMaxPictures = 256u;
constexpr int kSamples = 2;
constexpr int kWidth = RECOMP_COSTUME_PICTURE_WIDTH * kSamples;
constexpr int kHeight = RECOMP_COSTUME_PICTURE_HEIGHT * kSamples;
constexpr float kTop = 0.06f, kBottom = 0.12f; /* margins, as shares of the height */

struct Vec3 { float x, y, z; };
using Matrix = std::array<float, 16>;   /* row vectors, as the game's */
using Material = std::array<float, 17>; /* D3DMATERIAL8 */

/* One of a costume's two files: a host path, or an entry of a disc archive. */
struct Source {
    std::string path;
    uint8_t partition = 0u;
    uint16_t entry = 0u;
};

/* What the worker needs from guest memory, read by the game thread. */
struct Job {
    std::array<Vec3, kSkeletonBones> skeleton{};
    Source xpr, cat;
    std::vector<uint8_t> materials;
    char suitGirl[16]{};
    uint32_t suitId = 0u;
};

/* ---- Files ---------------------------------------------------------------- */

struct FileCloser { void operator()(FILE *f) const { std::fclose(f); } };
using HostFile = std::unique_ptr<FILE, FileCloser>;

bool seekTo(FILE *f, uint64_t at)
{
#ifdef _WIN32
    return _fseeki64(f, static_cast<long long>(at), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(at), SEEK_SET) == 0;
#endif
}

uint64_t fileSize(FILE *f)
{
#ifdef _WIN32
    const long long size = _fseeki64(f, 0, SEEK_END) == 0 ? _ftelli64(f) : -1;
#else
    const long long size = fseeko(f, 0, SEEK_END) == 0 ? ftello(f) : -1;
#endif
    return size > 0 ? static_cast<uint64_t>(size) : 0u;
}

/* Bounds-checked little-endian reads: past the end they give 0 and set bad. */
struct Bytes {
    std::vector<uint8_t> data;
    mutable bool bad = false;

    bool has(size_t at, size_t size) const { return at <= data.size() && size <= data.size() - at; }
    template <typename T> T get(size_t at) const
    {
        T value{};
        if (has(at, sizeof value)) std::memcpy(&value, data.data() + at, sizeof value);
        else bad = true;
        return value;
    }
    uint8_t u8(size_t at) const { return get<uint8_t>(at); }
    uint16_t u16(size_t at) const { return get<uint16_t>(at); }
    uint32_t u32(size_t at) const { return get<uint32_t>(at); }
    float f32(size_t at) const
    {
        const float value = get<float>(at);
        if (std::isfinite(value)) return value;
        bad = true;
        return 0.0f;
    }
    Vec3 vec3(size_t at) const { return {f32(at), f32(at + 4u), f32(at + 8u)}; }
};

bool readFile(const std::string &path, size_t limit, Bytes &out)
{
    const HostFile f(std::fopen(path.c_str(), "rb"));
    if (!f) return false;
    const uint64_t size = fileSize(f.get());
    if (size == 0u || size > limit || !seekTo(f.get(), 0u)) return false;
    out.data.resize(static_cast<size_t>(size));
    return std::fread(out.data.data(), 1u, out.data.size(), f.get()) == out.data.size();
}

bool readBase(void *context, uint64_t offset, void *buffer, uint32_t length, uint32_t *read)
{
    auto *f = static_cast<FILE *>(context);
    if (!seekTo(f, offset)) return false;
    *read = static_cast<uint32_t>(std::fread(buffer, 1u, length, f));
    return *read == length || std::ferror(f) == 0;
}

/* An archive entry as the game reads it: from a mod's whole archive, or through the mods' overlay. */
bool readEntry(const Source &source, size_t limit, Bytes &out)
{
    static const char *const archives[] = {"datadvd.afs", "datahdd.afs", "datahdd2.afs"};
    if (source.partition >= std::size(archives) || recomp_disc_root_path == nullptr) return false;
    const std::string name = archives[source.partition], key = "doa2/" + name;
    const char *whole = recomp_mod_replacement(key.c_str());
    const HostFile f(std::fopen(
        (whole != nullptr ? std::string(whole) : std::string(recomp_disc_root_path) + "/DOA2/" + name).c_str(), "rb"));
    if (!f) return false;
    const RecompModOverlay *overlay = whole == nullptr ? recomp_mod_overlay(key.c_str(), fileSize(f.get())) : nullptr;
    const auto read = [&](uint64_t at, void *to, uint32_t length) {
        uint32_t got = 0u;
        return (overlay != nullptr ? recomp_mod_overlay_read(overlay, readBase, f.get(), at, to, length, &got)
                                   : readBase(f.get(), at, to, length, &got)) && got == length;
    };
    uint32_t head[2], place[2];
    if (!read(0u, head, sizeof head) || std::memcmp(head, "AFS", 4u) != 0 || source.entry >= head[1] ||
        !read(8u + 8u * uint64_t{source.entry}, place, sizeof place))
        return false;
    bool starts = false;
    const char *big = overlay != nullptr ? recomp_mod_overlay_big_xpr_at(overlay, place[0], &starts) : nullptr;
    if (big != nullptr) return readFile(big, limit, out); /* the overlay serves only its header */
    if (place[1] == 0u || place[1] > limit) return false;
    out.data.resize(place[1]);
    return read(place[0], out.data.data(), place[1]);
}

/* DOA2U XORs its disc files with MT19937 words plus a constant
   (tools/costume_format.py); the first word is the file's magic XORed with
   the seed. */
void decrypt(Bytes &file, uint32_t magic, size_t start, size_t length)
{
    const uint32_t seed = file.u32(0u) ^ magic;
    if (seed == 0u || !file.has(start, 0u)) return;
    std::mt19937 stream(seed);
    const size_t end = start + std::min(length, file.data.size() - start) / 4u * 4u;
    for (size_t at = start; at < end; at += 4u) {
        uint32_t word;
        std::memcpy(&word, &file.data[at], 4u);
        word ^= static_cast<uint32_t>(stream()) + 0x31415926u;
        std::memcpy(&file.data[at], &word, 4u);
    }
    std::memcpy(file.data.data(), &magic, 4u);
}

bool loadPair(const Job &job, Bytes &xpr, Bytes &cat)
{
    const auto read = [](const Source &s, size_t limit, Bytes &out) {
        return s.path.empty() ? readEntry(s, limit, out) : readFile(s.path, limit, out);
    };
    if (!read(job.xpr, kMaxXpr, xpr) || !read(job.cat, kMaxCat, cat)) return false;
    const uint32_t total = xpr.u32(4u);
    decrypt(xpr, 0x30525058u, 12u, total > 12u ? total - 12u : 0u);
    uint32_t length = 0u;
    for (size_t at = 16u; at >= 4u && length == 0u; at -= 4u) length = cat.u32(at);
    decrypt(cat, 0x20u, 20u, length);
    return !xpr.bad && !cat.bad;
}

/* ---- Rasterizer ------------------------------------------------------------ */

struct Texture {
    struct Level { uint32_t width, height; std::vector<uint8_t> bgra; };
    std::vector<Level> levels;

    const Level &level(unsigned wanted)
    {
        while (levels.size() <= wanted && (levels.back().width > 1u || levels.back().height > 1u)) {
            const Level &from = levels.back();
            const uint32_t sx = from.width > 1u ? 1u : 0u, sy = from.height > 1u ? 1u : 0u;
            Level to{from.width >> sx, from.height >> sy, {}};
            to.bgra.resize(size_t{to.width} * to.height * 4u);
            uint8_t *out = to.bgra.data();
            for (uint32_t y = 0u; y < to.height; ++y) {
                const uint8_t *a = from.bgra.data() + (size_t{y} << sy) * from.width * 4u;
                const uint8_t *b = a + size_t{sy} * from.width * 4u;
                for (uint32_t x = 0u; x < to.width; ++x, a += 4u << sx, b += 4u << sx)
                    for (unsigned c = 0u; c < 4u; ++c)
                        *out++ = static_cast<uint8_t>((a[c] + a[c + 4u * sx] + b[c] + b[c + 4u * sx] + 2u) / 4u);
            }
            levels.push_back(std::move(to));
        }
        return levels[std::min<size_t>(wanted, levels.size() - 1u)];
    }
};

bool decodeTexture(uint32_t format, uint32_t width, uint32_t height, const uint8_t *bytes, size_t size,
    const uint8_t *palette, size_t paletteSize, size_t &texels, Texture &out)
{
    if (width == 0u || height == 0u || width > 4096u || height > 4096u) return false;
    const size_t count = size_t{width} * height;
    if (count > kMaxTexels - texels) return false;
    texels += count;
    Texture::Level level{width, height, {}};
    if (format == RECOMP_D3D_TEXTURE_FORMAT_A8R8G8B8) {
        if (size < count * 4u) return false;
        level.bgra.resize(count * 4u);
        if (!recomp_d3d_texture_unswizzle(bytes, level.bgra.data(), width, height, 4u)) return false;
    } else if (format == RECOMP_D3D_TEXTURE_FORMAT_P8) {
        if (size < count || palette == nullptr || paletteSize < 1024u) return false;
        std::vector<uint8_t> index(count);
        if (!recomp_d3d_texture_unswizzle(bytes, index.data(), width, height, 1u)) return false;
        level.bgra.resize(count * 4u);
        for (size_t i = 0u; i < count; ++i) std::memcpy(&level.bgra[i * 4u], palette + index[i] * 4u, 4u);
    } else if (!recomp_texture_pack_decode_bc(bytes, size, format, width, height, level.bgra)) {
        return false;
    }
    out.levels.push_back(std::move(level));
    return true;
}

/* A strip or list of vertices {position, normal, uv} in model space: metres,
   hips at the origin, Y up, the face toward +Z and the left hand at +X. */
struct Draw {
    const float *vertices;
    size_t vertexCount;
    const uint8_t *indices; /* u16 */
    size_t indexCount;
    bool strip, blend;
    uint32_t alphaRef; /* texels with less alpha are left out */
    Material material;
    Texture *texture;
};

struct Canvas {
    std::vector<float> depth = std::vector<float>(size_t{kWidth} * kHeight, -INFINITY);
    std::vector<float> color = std::vector<float>(size_t{kWidth} * kHeight * 4u); /* premultiplied */
    float scale = 1.0f, top = 0.0f; /* samples per metre; model Y at the first row */
    size_t triangles = 0u, samples = 0u;
};

struct Corner { float x, y, z, u, v, light, facing; };

Corner project(const Canvas &canvas, const float *v)
{
    const float facing = v[5] < 0.0f ? -1.0f : 1.0f; /* the back of a one-sided sheet */
    const float key = facing * (v[3] * -0.36f + v[4] * 0.48f + v[5] * 0.80f); /* above and left of the camera */
    return {kWidth * 0.5f + v[0] * canvas.scale, (canvas.top - v[1]) * canvas.scale, v[2],
        v[6], v[7], std::max(key, 0.0f), v[5]};
}

void drawTriangle(Canvas &canvas, const Draw &draw, const Corner &a, const Corner &b, const Corner &c)
{
    for (const Corner *k : {&a, &b, &c}) /* also false for NaN */
        if (!(std::fabs(k->x) < 1e5f && std::fabs(k->y) < 1e5f && std::fabs(k->z) < 1e5f &&
              std::fabs(k->u) < 1e4f && std::fabs(k->v) < 1e4f)) return;
    const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
    if (std::fabs(area) < 1e-6f) return;
    const int x0 = std::max(0, static_cast<int>(std::ceil(std::min({a.x, b.x, c.x}) - 0.5f)));
    const int x1 = std::min(kWidth - 1, static_cast<int>(std::floor(std::max({a.x, b.x, c.x}) - 0.5f)));
    const int y0 = std::max(0, static_cast<int>(std::ceil(std::min({a.y, b.y, c.y}) - 0.5f)));
    const int y1 = std::min(kHeight - 1, static_cast<int>(std::floor(std::max({a.y, b.y, c.y}) - 0.5f)));
    if (x0 > x1 || y0 > y1) return;
    canvas.samples += static_cast<size_t>(x1 - x0 + 1) * static_cast<size_t>(y1 - y0 + 1);
    const Texture::Level *texture = nullptr;
    if (draw.texture != nullptr) {
        const Texture::Level &full = draw.texture->levels[0];
        const float texels = std::fabs((b.u - a.u) * (c.v - a.v) - (c.u - a.u) * (b.v - a.v)) *
            static_cast<float>(full.width) * static_cast<float>(full.height);
        const float lod = 0.5f * std::log2(std::max(texels / std::fabs(area), 1.0f));
        texture = &draw.texture->level(static_cast<unsigned>(std::min(lod + 0.5f, 12.0f)));
    }
    const float inverse = 1.0f / area;
    const float dxB = (c.y - a.y) * inverse, dyB = -(c.x - a.x) * inverse;
    const float dxC = -(b.y - a.y) * inverse, dyC = (b.x - a.x) * inverse;
    const Material &m = draw.material;
    /* A lining lies on its cloth, normals turned the other way: the side that
       faces the camera wins. */
    const float behind = a.facing + b.facing + c.facing < 0.0f ? 0.003f : 0.0f;
    for (int y = y0; y <= y1; ++y) {
        const float py = static_cast<float>(y) + 0.5f - a.y;
        for (int x = x0; x <= x1; ++x) {
            const float px = static_cast<float>(x) + 0.5f - a.x;
            const float wb = px * dxB + py * dyB, wc = px * dxC + py * dyC, wa = 1.0f - wb - wc;
            if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
            const size_t at = static_cast<size_t>(y) * kWidth + static_cast<size_t>(x);
            const float z = wa * a.z + wb * b.z + wc * c.z - behind;
            if (z < canvas.depth[at]) continue;
            float texel[3] = {1.0f, 1.0f, 1.0f};
            uint32_t textureAlpha = 255u;
            if (texture != nullptr) {
                float u = wa * a.u + wb * b.u + wc * c.u, v = wa * a.v + wb * b.v + wc * c.v;
                u -= std::floor(u);
                v -= std::floor(v);
                const uint32_t tx = std::min(static_cast<uint32_t>(u * static_cast<float>(texture->width)), texture->width - 1u);
                const uint32_t ty = std::min(static_cast<uint32_t>(v * static_cast<float>(texture->height)), texture->height - 1u);
                const uint8_t *bgra = &texture->bgra[(size_t{ty} * texture->width + tx) * 4u];
                for (unsigned k = 0u; k < 3u; ++k) texel[k] = static_cast<float>(bgra[2u - k]) / 255.0f;
                textureAlpha = bgra[3];
            }
            if (textureAlpha < draw.alphaRef) continue;
            const float alpha = draw.blend ? std::clamp(static_cast<float>(textureAlpha) / 255.0f * m[3], 0.0f, 1.0f) : 1.0f;
            if (alpha < 0.02f) continue;
            const float light = wa * a.light + wb * b.light + wc * c.light;
            float *out = &canvas.color[at * 4u];
            for (unsigned k = 0u; k < 3u; ++k) {
                const float lit = m[4u + k] * 0.5f + m[k] * light * 0.7f + m[12u + k];
                out[k] = std::min(std::max(0.0f, texel[k] * lit), 1.0f) * alpha + out[k] * (1.0f - alpha); /* NaN gives 0 */
            }
            out[3] = alpha + out[3] * (1.0f - alpha);
            if (alpha >= 0.5f) canvas.depth[at] = z;
        }
    }
}

bool drawMesh(Canvas &canvas, const Draw &draw)
{
    if (draw.indexCount < 3u) return true;
    const size_t step = draw.strip ? 1u : 3u, count = (draw.indexCount - 3u) / step + 1u;
    if (count > kMaxTriangles - canvas.triangles) return false;
    canvas.triangles += count;
    for (size_t t = 0u; t < count; ++t) {
        uint16_t i[3];
        std::memcpy(i, draw.indices + t * step * 2u, sizeof i);
        if (i[0] >= draw.vertexCount || i[1] >= draw.vertexCount || i[2] >= draw.vertexCount) return false;
        if (i[0] == i[1] || i[1] == i[2] || i[0] == i[2]) continue;
        if (canvas.samples > kMaxSamples) return false;
        drawTriangle(canvas, draw, project(canvas, draw.vertices + i[0] * 8u),
            project(canvas, draw.vertices + i[1] * 8u), project(canvas, draw.vertices + i[2] * 8u));
    }
    return true;
}

bool drawAll(Canvas &canvas, const std::vector<Draw> &draws)
{
    for (const bool blend : {false, true})
        for (const Draw &draw : draws)
            if (draw.blend == blend && !drawMesh(canvas, draw)) return false;
    return !draws.empty();
}

std::vector<uint8_t> resolve(const Canvas &canvas)
{
    std::vector<uint8_t> rgba(RECOMP_COSTUME_PICTURE_BYTES);
    uint8_t *out = rgba.data();
    for (int y = 0; y < kHeight; y += kSamples)
        for (int x = 0; x < kWidth; x += kSamples, out += 4) {
            float sum[4] = {};
            for (int s = 0; s < kSamples * kSamples; ++s) {
                const size_t at = static_cast<size_t>(y + s / kSamples) * kWidth + static_cast<size_t>(x + s % kSamples);
                for (unsigned k = 0u; k < 4u; ++k) sum[k] += canvas.color[at * 4u + k];
            }
            if (sum[3] <= 0.0f) continue;
            for (unsigned k = 0u; k < 3u; ++k)
                out[k] = static_cast<uint8_t>(std::clamp(sum[k] / sum[3], 0.0f, 1.0f) * 255.0f + 0.5f);
            out[3] = static_cast<uint8_t>(std::min(sum[3] / (kSamples * kSamples), 1.0f) * 255.0f + 0.5f);
        }
    return rgba;
}

/* ---- Pose ------------------------------------------------------------------ */

struct Pose {
    std::array<Vec3, kBones> rest{}; /* bone origins in the T-pose the files are made in */
    std::array<Matrix, kBones> world{};
};

Vec3 transform(const Matrix &m, const Vec3 &v, float w)
{
    return {v.x * m[0] + v.y * m[4] + v.z * m[8] + w * m[12],
        v.x * m[1] + v.y * m[5] + v.z * m[9] + w * m[13],
        v.x * m[2] + v.y * m[6] + v.z * m[10] + w * m[14]};
}

/* The T-pose with the arms lowered. At rest every bone has the model's axes. */
Pose standingPose(const std::array<Vec3, kSkeletonBones> &skeleton)
{
    static constexpr uint8_t parents[][2] = {{0, 2}, {1, 0}, {17, 1}, {21, 1}, {8, 0}, {4, 8}, {5, 4},
        {14, 0}, {10, 14}, {11, 10}, {6, 2}, {7, 6}, {3, 7}, {12, 2}, {13, 12}, {9, 13}};
    static constexpr uint8_t twists[][2] = {{24, 4}, {28, 4}, {25, 10}, {29, 10}}; /* forearm frames */
    constexpr float kArmDrop = 1.25f; /* radians below level */
    Pose pose;
    pose.world.fill({1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1});
    for (const auto &[bone, parent] : parents) {
        const Vec3 &o = skeleton[bone], &r = pose.rest[parent];
        const Vec3 at = transform(pose.world[parent], o, 1.0f);
        pose.rest[bone] = {r.x + o.x, r.y + o.y, r.z + o.z};
        Matrix m = pose.world[parent];
        if (bone == 8u || bone == 14u) {
            const float c = std::cos(kArmDrop), s = std::sin(kArmDrop) * (bone == 8u ? -1.0f : 1.0f);
            m = {c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        }
        m[12] = at.x;
        m[13] = at.y;
        m[14] = at.z;
        pose.world[bone] = m;
    }
    for (const auto &[bone, source] : twists) {
        pose.rest[bone] = pose.rest[source];
        pose.world[bone] = pose.world[source];
    }
    return pose;
}

/* The scale comes from the skeleton alone, so a fighter's costumes line up.
   Broad shoulders (Tengu, for his wings) need more width than height. */
void frame(Canvas &canvas, const Pose &pose)
{
    const float head = pose.rest[1].y + 0.25f, feet = pose.rest[3].y - 0.12f, shoulder = pose.rest[8].x;
    canvas.scale = std::min(kHeight * (1.0f - kTop - kBottom) / std::max(head - feet, 0.5f),
        kWidth * 0.5f / std::max(shoulder * 2.2f, 0.1f));
    canvas.top = feet + (1.0f - kBottom) * kHeight / canvas.scale;
}

/* ---- DOA2U costumes ---------------------------------------------------------- */

struct Object {
    size_t materials = 0u, end = 0u, vertices = 0u, indices = 0u;
    uint32_t vertexCount = 0u, indexCount = 0u, weights = 0u;
};

/* The model of an XPR0 file (parse_xpr in tools/costume_format.py). */
struct Model {
    const Bytes &file;
    std::vector<Object> objects;
    std::vector<size_t> textureRecords;
    std::vector<Texture> textures;
    size_t dataAt = 0u, texels = 0u, vertices = 0u, records = 0u;

    explicit Model(const Bytes &xpr) : file(xpr) {}

    bool parse()
    {
        static constexpr uint8_t recordSizes[8] = {12, 12, 20, 12, 20, 20, 0, 0};
        dataAt = file.u32(8u);
        size_t mdl = 0u, mdlEnd = 0u;
        if (file.u32(0u) != 0x30525058u || dataAt > file.data.size()) return false;
        for (size_t p = 12u; p + 4u <= dataAt;) {
            const uint32_t word = file.u32(p);
            if (word == 0xffffffffu) break;
            if ((word & 0x80000000u) != 0u) {
                const size_t size = file.u32(p + 4u);
                if (file.u32(p + 8u) == 0x004c444du) { /* "MDL" */
                    mdl = p + 8u;
                    mdlEnd = mdl + size;
                }
                p += 8u + size;
                continue;
            }
            const unsigned kind = word >> 16 & 7u;
            if (recordSizes[kind] == 0u) return false;
            if (kind == 4u) textureRecords.push_back(p);
            p += recordSizes[kind];
        }
        const uint32_t count = file.u32(mdl + 4u);
        if (mdl == 0u || mdlEnd > dataAt || count == 0u || count > kMaxObjects) return false;
        for (uint32_t i = 0u; i < count; ++i) {
            const size_t at = file.u32(mdl + 0x14u + 4u * i);
            Object o;
            o.end = i + 1u < count ? file.u32(mdl + 0x18u + 4u * i) : mdlEnd;
            o.weights = file.u32(at + 4u);
            o.materials = at + 0xa0u;
            /* Every costume keeps one mesh per object, in the first of four slots. */
            o.vertexCount = file.u32(at + 0x20u);
            o.vertices = file.u32(at + 0x24u);
            o.indexCount = file.u32(at + 0x28u);
            o.indices = file.u32(at + 0x2cu);
            if (file.u32(at) != 0x004a424fu || file.u32(at + 8u) != 4u || /* "OBJ", not DOA3's compact kind */
                o.weights > 3u || o.end > dataAt || o.vertexCount > 0x10000u ||
                !file.has(o.indices, o.indexCount * size_t{2}))
                return false;
            vertices += o.vertexCount;
            objects.push_back(o);
        }
        textures.resize(textureRecords.size());
        return !file.bad && vertices <= kMaxVertices;
    }

    Texture *texture(uint32_t index)
    {
        if (index >= textures.size()) return nullptr; /* 0x888 is the game's reflection map */
        Texture &t = textures[index];
        if (t.levels.empty()) {
            const size_t record = textureRecords[index], at = dataAt + file.u32(record + 4u);
            const uint32_t format = file.u32(record + 12u);
            if (!file.has(at, 1u) || file.u32(record + 16u) != 0u ||
                !decodeTexture(format >> 8 & 0xffu, 1u << (format >> 20 & 15u), 1u << (format >> 24 & 15u),
                    file.data.data() + at, file.data.size() - at, nullptr, 0u, texels, t)) {
                file.bad = true;
                return nullptr;
            }
        }
        return &t;
    }

    /* Appends an object's strips over its posed vertices. materials holds the
       80-byte override records, the last match winning. */
    bool addDraws(uint32_t index, const std::vector<float> &vertices, const Bytes &materials, std::vector<Draw> &draws)
    {
        const Object &o = objects[index];
        uint32_t number = 0u;
        for (size_t q = o.materials; q + 0x80u <= o.end; ++number) {
            const uint32_t id = file.u32(q), size = file.u32(q + 4u), stages = file.u32(q + 0x64u);
            if ((id & 0x80000000u) == 0u || stages > 16u || size != 0x80u + 16u * stages || size > o.end - q) break;
            Draw d{};
            d.vertices = vertices.data();
            d.vertexCount = vertices.size() / 8u;
            d.strip = true;
            d.blend = (id & 3u) != 0u;
            const uint32_t tag = file.u32(q + 0x6cu); /* the specular colour the game knows it by */
            const Bytes *colors = &file;
            size_t colorsAt = q + 0x20u;
            for (size_t r = 0u; r < materials.data.size(); r += kMaterialRecord) {
                const uint8_t kind = materials.u8(r); /* 1 one material, 2 an object's, 3 all */
                if (kind != 1u && materials.u32(r + 4u) != tag) continue;
                if (kind != 3u && materials.u16(r + 8u) != index) continue;
                if (kind == 1u && materials.u16(r + 10u) != number) continue;
                colors = &materials;
                colorsAt = r + 12u;
            }
            for (size_t k = 0u; k < d.material.size(); ++k) d.material[k] = colors->f32(colorsAt + 4u * k);
            if (stages != 0u) d.texture = texture(file.u32(q + 0x70u));
            const size_t tail = q + size - 16u;
            const uint32_t stride = file.u32(tail), first = file.u32(tail + 4u);
            d.indexCount = file.u32(tail + 8u) + size_t{2};
            if (file.bad || ++records > kMaxDraws || first > o.indexCount || d.indexCount > o.indexCount - first) return false;
            d.indices = file.data.data() + o.indices + first * size_t{2};
            if (stride == 32u) draws.push_back(d); /* 24-byte vertices are effects */
            q += size;
        }
        return !file.bad;
    }
};

/* Who draws what where, from a costume's .cat. */
struct Figure {
    const Bytes &cat;
    const Model &model;
    const Pose &pose;
    std::vector<std::vector<float>> posed; /* per object; empty until placed */
    std::vector<uint32_t> order;

    Figure(const Bytes &file, const Model &m, const Pose &p) : cat(file), model(m), pose(p), posed(m.objects.size()) {}

    /* share holds each vertex's sixteenths of `other`; empty for a rigid object. */
    bool place(uint32_t object, uint32_t bone, uint32_t other, const std::vector<uint8_t> &share, const Matrix *local)
    {
        if (object >= posed.size() || bone >= kBones || other >= kBones) return false;
        const Object &o = model.objects[object];
        std::vector<float> &out = posed[object];
        if (!out.empty() || o.vertexCount == 0u) return true;
        const size_t stride = 32u + 4u * o.weights;
        if (!model.file.has(o.vertices, o.vertexCount * stride)) return false;
        out.resize(o.vertexCount * size_t{8});
        const Vec3 &ra = pose.rest[bone], &rb = pose.rest[other];
        for (size_t i = 0u; i < o.vertexCount; ++i) {
            float *v = &out[i * 8u];
            /* Blend weights lie between position and normal; they mix legs and
               hips, which this pose leaves as modelled. */
            const uint8_t *from = model.file.data.data() + o.vertices + i * stride;
            std::memcpy(v, from, 12u);
            std::memcpy(v + 3, from + stride - 20u, 20u);
            Vec3 at{v[0], v[1], v[2]}, normal{v[3], v[4], v[5]};
            if (local != nullptr) {
                at = transform(*local, at, 1.0f);
                normal = transform(*local, normal, 0.0f);
            }
            Vec3 p = transform(pose.world[bone], at, 1.0f), n = transform(pose.world[bone], normal, 0.0f);
            if (!share.empty() && share[i] != 0u) {
                const float w = static_cast<float>(share[i]) / 16.0f;
                const Vec3 q = transform(pose.world[other],
                    {at.x + ra.x - rb.x, at.y + ra.y - rb.y, at.z + ra.z - rb.z}, 1.0f);
                const Vec3 m = transform(pose.world[other], normal, 0.0f);
                p = {p.x + (q.x - p.x) * w, p.y + (q.y - p.y) * w, p.z + (q.z - p.z) * w};
                n = {n.x + (m.x - n.x) * w, n.y + (m.y - n.y) * w, n.z + (m.z - n.z) * w};
            }
            const float moved[6] = {p.x, p.y, p.z, n.x, n.y, n.z};
            std::memcpy(v, moved, sizeof moved);
        }
        order.push_back(object);
        return true;
    }

    /* Section D: skin between two bones, with each vertex's share of the second. */
    bool addJoints()
    {
        const size_t base = cat.u32(16u);
        for (uint32_t j = 0u; j < 64u; ++j) {
            const uint32_t offset = cat.u32(base + 4u * j);
            if (offset == 0u) break;
            const size_t record = base + offset;
            const uint32_t object = cat.u8(record + 8u), bone = cat.u8(record + 9u), other = cat.u8(record + 10u);
            if (bone == other) continue;
            if (object >= posed.size()) return false;
            std::vector<uint8_t> share(model.objects[object].vertexCount);
            size_t p = base + cat.u32(record);
            for (uint32_t w = cat.u32(p); w >= 1u && w <= 16u; w = cat.u32(p)) {
                for (p += 4u; !cat.bad && cat.u32(p) != 0xffffffffu; p += 4u)
                    for (; !cat.bad && cat.u32(p) != 0xffffffffu; p += 4u) {
                        const size_t vertex = cat.u32(p) / 32u;
                        if (vertex >= share.size()) return false;
                        share[vertex] = static_cast<uint8_t>(w);
                    }
                p += 4u;
            }
            if (cat.bad || !place(object, bone, other, share, nullptr)) return false;
        }
        return !cat.bad;
    }

    size_t section(uint32_t tag) const
    {
        for (size_t p = 20u; cat.u32(p) != 0u; p += 8u)
            if (cat.u32(p + 4u) == tag) return 20u + size_t{cat.u32(p)};
        return 0u;
    }

    /* Section A, tag 1: the high-detail list, {1, bone, object} or, for hip
       and knee skin with blend weights in its vertices, {2, joint, object}. */
    bool addList()
    {
        static constexpr uint8_t joints[] = {6, 12, 7, 13}; /* from joint 6 */
        size_t p = section(1u);
        if (p == 0u) return false;
        for (; cat.u8(p) == 1u || cat.u8(p) == 2u; p += 3u) {
            uint32_t bone = cat.u8(p + 1u);
            if (cat.u8(p) == 2u) {
                if (bone < 6u || bone - 6u >= std::size(joints)) continue;
                bone = joints[bone - 6u];
            } else if (bone == 0x80u || bone == 0x81u) {
                bone -= 0x80u - 24u; /* the wrist halves of the forearms */
            }
            if (!place(cat.u8(p + 2u), bone, 0u, {}, nullptr)) return false;
        }
        return !cat.bad;
    }

    /* Link i of a chain of rigid objects, straight along its direction at rest:
       the solver (0x591a0) stops where the chain's pull and gravity cancel. */
    Matrix linkAt(size_t record, uint32_t i) const
    {
        const float along = cat.f32(record + 4u) * static_cast<float>(i);
        const float gravity = cat.f32(record + 8u), carry = cat.f32(record + 16u);
        const Vec3 root = cat.vec3(record + 0x14u);
        Vec3 d = cat.vec3(record + 0x24u);
        d.y -= gravity / (2.0f * std::max(1.0f - carry, 0.05f));
        const float size = std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
        d = size > 1e-6f ? Vec3{d.x / size, d.y / size, d.z / size} : Vec3{0.0f, -1.0f, 0.0f};
        /* link_frame in tools/costume_doa1_physics.py, for row vectors. */
        const float ax = std::atan2(d.z, d.y) + 3.14159265f, az = std::atan2(d.x, std::hypot(d.y, d.z));
        const float cx = std::cos(ax), sx = std::sin(ax), cz = std::cos(az), sz = std::sin(az);
        return {cz, cx * sz, sx * sz, 0, -sz, cx * cz, sx * cz, 0, 0, -sx, cx, 0,
            root.x + d.x * along, root.y + d.y * along, root.z + d.z * along, 1};
    }

    /* Section B: the hair, skirts and accessories that the physics draws.
       shortcut: strands and cloth keep the shape they were modelled in, a
       link object used twice is drawn once and pieces hung from another piece
       (bone 0x80 up) are left out; solve and repeat them if one is missed. */
    bool addPhysics()
    {
        const size_t base = cat.u32(8u);
        for (uint32_t k = 0u; k < 512u; ++k) {
            const uint32_t kind = cat.u32(base + 8u * k);
            const size_t record = base + cat.u32(base + 8u * k + 4u);
            if (kind == 0xffu) break;
            uint32_t object, bone;
            if (kind == 1u) {
                const size_t ids = base + cat.u32(record + 0x4cu);
                bone = cat.u8(record + 1u);
                object = cat.u16(ids + 2u);
                if (cat.u16(ids) < 0xfffeu) { /* an object per link, not vertices of one */
                    for (uint32_t i = 0u; i < cat.u8(record); ++i) {
                        const Matrix local = linkAt(record, i);
                        const uint32_t link = cat.u16(ids + 2u * i);
                        if (bone < kBones && link < posed.size() && !place(link, bone, 0u, {}, &local)) return false;
                    }
                    continue;
                }
            } else if (kind == 2u) {
                bone = cat.u8(record + 2u);
                object = cat.u8(record + 4u);
            } else if (kind == 3u && cat.u8(record + 2u) != 0u) { /* 0: a prop only some poses show */
                bone = cat.u8(record + 3u);
                object = cat.u16(record);
            } else {
                continue;
            }
            if (cat.bad) return false;
            if (bone < kBones && object < posed.size() && !place(object, bone, 0u, {}, nullptr)) return false;
        }
        return !cat.bad;
    }
};

bool drawCostume(const Job &job, Canvas &canvas)
{
    Bytes xpr, cat;
    if (!loadPair(job, xpr, cat)) return false;
    Model model(xpr);
    if (!model.parse()) return false;
    const Pose pose = standingPose(job.skeleton);
    Figure figure(cat, model, pose);
    if (!figure.addList() || !figure.addJoints() || !figure.addPhysics()) return false;

    /* The costume's own colours, then the game's and the fighter's over them. */
    Bytes materials;
    if (size_t own = figure.section(3u); own != 0u)
        for (uint32_t i = 0u; i < kMaterialRecords && cat.u8(own) != 0xffu; ++i, own += kMaterialRecord) {
            if (!cat.has(own, kMaterialRecord)) return false;
            const auto from = cat.data.begin() + static_cast<ptrdiff_t>(own);
            materials.data.insert(materials.data.end(), from, from + kMaterialRecord);
        }
    materials.data.insert(materials.data.end(), job.materials.begin(), job.materials.end());
    std::vector<Draw> draws;
    for (const uint32_t object : figure.order)
        if (!model.addDraws(object, figure.posed[object], materials, draws)) return false;
    frame(canvas, pose);
    return !cat.bad && !materials.bad && drawAll(canvas, draws);
}

/* ---- DOAXBV suits ----------------------------------------------------------- */

struct Suits {
    RecompSuitPack *pack = nullptr;
    RecompSuitDisc *disc = nullptr;
    RecompSuitPack *accessories = nullptr;
    bool opened = false;

    Suits() = default;
    Suits(const Suits &) = delete;
    Suits &operator=(const Suits &) = delete;
    ~Suits()
    {
        recomp_suit_pack_close(pack);
        recomp_suit_pack_close(accessories);
        recomp_suit_disc_close(disc);
    }

    void open()
    {
        if (opened) return;
        opened = true;
        recomp_costume_menu_open_source(&pack, &disc);
        accessories = recomp_accessory_open_pack(disc);
    }
};

struct AssetFree { void operator()(RecompCostumeAsset *a) const { recomp_costume_asset_free(a); } };

using Asset = std::unique_ptr<RecompCostumeAsset, AssetFree>;

struct SuitPose : RecompCostumeFighterPose {
    SuitPose() : RecompCostumeFighterPose{} {}
    SuitPose(const SuitPose &) = delete;
    SuitPose &operator=(const SuitPose &) = delete;
    ~SuitPose() { recomp_costume_pose_free(this); }
};

/* The job's suit or accessory: at the menu's index, or wherever this thread's own handle has it. */
Asset loadAsset(RecompSuitPack *pack, RecompSuitDisc *disc, const Job &job, uint32_t index)
{
    if (pack == nullptr || job.suitGirl[0] == '\0') return nullptr;
    const uint32_t count = recomp_suit_pack_suit_count(pack);
    auto matches = [&](uint32_t i) {
        if (i >= count) return false;
        const RecompSuitPackSuit *su = recomp_suit_pack_suit(pack, i);
        if (su == nullptr || su->suit != job.suitId) return false;
        const RecompSuitPackGirl *gi = recomp_suit_pack_girl(pack, su->girl);
        return gi != nullptr && std::strcmp(gi->name, job.suitGirl) == 0;
    };
    uint32_t workerIndex = UINT32_MAX;
    if (matches(index)) {
        workerIndex = index;
    } else {
        for (uint32_t i = 0u; i < count; ++i)
            if (matches(i)) { workerIndex = i; break; }
    }
    if (workerIndex == UINT32_MAX) return nullptr;
    Asset asset(static_cast<RecompCostumeAsset *>(std::calloc(1u, sizeof(RecompCostumeAsset))));
    if (!asset || !recomp_costume_asset_load(pack, workerIndex, 0u, disc, asset.get())) return nullptr;
    return asset;
}

bool drawPosed(const RecompCostumeAsset *asset, Canvas &canvas)
{
    std::vector<Texture> textures(asset->texture_count);
    std::vector<Draw> draws;
    size_t texels = 0u;
    for (uint32_t i = 0u; i < asset->part_count; ++i) {
        const RecompCostumePart &p = asset->parts[i];
        if (p.vertex_count == 0u || p.index_count == 0u ||
            (p.primitive != RECOMP_D3D_PT_TRIANGLELIST && p.primitive != RECOMP_D3D_PT_TRIANGLESTRIP)) continue;
        Draw d{};
        d.vertices = p.skinned;
        d.vertexCount = p.vertex_count;
        d.indices = reinterpret_cast<const uint8_t *>(p.indices);
        d.indexCount = p.index_count;
        d.strip = p.primitive == RECOMP_D3D_PT_TRIANGLESTRIP;
        d.blend = (p.flags & 1u) != 0u;
        d.alphaRef = p.has_alpha_test && p.alpha_test ? p.alpha_ref : 0u;
        if (p.has_material) std::copy_n(p.material, d.material.size(), d.material.begin());
        else std::fill_n(d.material.begin(), 8u, 1.0f);
        if (p.texture >= 0) {
            const RecompCostumeTexture &t = asset->textures[p.texture];
            Texture &decoded = textures[static_cast<size_t>(p.texture)];
            if (decoded.levels.empty() && !decodeTexture(t.desc.format_byte, t.desc.width, t.desc.height, t.bytes,
                    t.byte_count, t.palette, t.palette_count, texels, decoded)) return false;
            d.texture = &decoded;
        }
        draws.push_back(d);
    }
    return drawAll(canvas, draws);
}

bool drawSuit(Suits &suits, const Job &job, uint32_t index, Canvas &canvas)
{
    suits.open();
    const Asset asset = loadAsset(suits.pack, suits.disc, job, index);
    if (!asset) return false;
    const Pose pose = standingPose(job.skeleton);
    const float relaxed[2] = {0.0f, 0.0f};
    float bones[RECOMP_COSTUME_DOAX_BONES][16];
    static_assert(sizeof bones == sizeof pose.world);
    std::memcpy(bones, pose.world.data(), sizeof bones);
    SuitPose suitPose;
    recomp_costume_pose_fighter(&suitPose, asset.get(), bones, 1u, false, false, relaxed, relaxed, nullptr);
    frame(canvas, pose);
    return drawPosed(asset.get(), canvas);
}

/* The accessory alone, turned to show its outer side and filling the picture. */
bool drawAccessory(Suits &suits, const Job &job, uint32_t index, Canvas &canvas)
{
    suits.open();
    const Asset asset = loadAsset(suits.accessories, suits.disc, job, index);
    if (!asset) return false;
    for (uint32_t i = 0u; i < asset->part_count; ++i) /* heels without the feet in them */
        if (recomp_costume_part_is_foot(&asset->parts[i])) asset->parts[i].vertex_count = 0u;
    float bones[RECOMP_COSTUME_DOAX_BONES][16] = {};
    for (auto &bone : bones)
        for (unsigned i = 0u; i < 4u; ++i) bone[i * 5u] = 1.0f;
    for (const uint32_t foot : {3u, 9u}) bones[foot][12] = foot == 3u ? 0.08f : -0.08f; /* a pair, side by side */
    recomp_costume_pose_accessory(asset.get(), bones);

    const auto bounds = [&](float low[3], float high[3]) {
        std::fill_n(low, 3u, INFINITY);
        std::fill_n(high, 3u, -INFINITY);
        for (uint32_t i = 0u; i < asset->part_count; ++i)
            for (size_t v = 0u; v < asset->parts[i].vertex_count; ++v)
                for (unsigned c = 0u; c < 3u; ++c) {
                    low[c] = std::min(low[c], asset->parts[i].skinned[v * 8u + c]);
                    high[c] = std::max(high[c], asset->parts[i].skinned[v * 8u + c]);
                }
    };
    float low[3], high[3];
    bounds(low, high);
    /* A hairpin faces the side it is worn on. */
    const float yaw = low[0] > 0.0f && asset->parts[0].bones[0] == 1u ? -1.4f :
        high[0] < 0.0f && asset->parts[0].bones[0] == 1u ? 1.4f : 0.6f;
    const float pitch = 0.35f;
    const float cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
    const Matrix turn = {cy, sy * sp, -sy * cp, 0, 0, cp, sp, 0, sy, -cy * sp, cy * cp, 0, 0, 0, 0, 1};
    for (uint32_t i = 0u; i < asset->part_count; ++i)
        for (size_t v = 0u; v < asset->parts[i].vertex_count; ++v) {
            float *p = asset->parts[i].skinned + v * 8u;
            const Vec3 at = transform(turn, {p[0], p[1], p[2]}, 0.0f), normal = transform(turn, {p[3], p[4], p[5]}, 0.0f);
            const float turned[6] = {at.x, at.y, at.z, normal.x, normal.y, normal.z};
            std::memcpy(p, turned, sizeof turned);
        }
    bounds(low, high);
    if (!(high[0] > low[0]) || !(high[1] > low[1])) return false;
    canvas.scale = 0.9f * std::min(kWidth / (high[0] - low[0]), kHeight / (high[1] - low[1]));
    canvas.top = (low[1] + high[1]) * 0.5f + kHeight * 0.5f / canvas.scale;
    for (uint32_t i = 0u; i < asset->part_count; ++i)
        for (size_t v = 0u; v < asset->parts[i].vertex_count; ++v)
            asset->parts[i].skinned[v * 8u] -= (low[0] + high[0]) * 0.5f;
    return drawPosed(asset.get(), canvas);
}

/* ---- Cache and worker --------------------------------------------------------- */

struct Picture {
    RecompCostumePictureState state = RECOMP_COSTUME_PICTURE_PENDING;
    Job job;
    std::vector<uint8_t> rgba;
    uint64_t used = 0u;
};

struct State {
    std::mutex lock;
    std::condition_variable wake;
    std::thread worker;
    bool stop = false;
    uint64_t clock = 0u;
    std::vector<uint32_t> wanted[2];
    std::unordered_map<uint32_t, Picture> pictures;

    bool isWanted(uint32_t key) const
    {
        return std::any_of(std::begin(wanted), std::end(wanted), [key](const std::vector<uint32_t> &keys) {
            return std::find(keys.begin(), keys.end(), key) != keys.end();
        });
    }

    /* The most wanted picture still to draw, the two sides in turn, or 0. */
    uint32_t next() const
    {
        for (size_t i = 0u; i < RECOMP_COSTUME_PICTURE_WANTED; ++i)
            for (const std::vector<uint32_t> &keys : wanted) {
                if (i >= keys.size()) continue;
                const auto found = pictures.find(keys[i]);
                if (found != pictures.end() && found->second.state == RECOMP_COSTUME_PICTURE_PENDING) return keys[i];
            }
        return 0u;
    }

    void evict()
    {
        while (pictures.size() > kMaxPictures) {
            auto oldest = pictures.end();
            for (auto it = pictures.begin(); it != pictures.end(); ++it)
                if ((oldest == pictures.end() || it->second.used < oldest->second.used) && !isWanted(it->first))
                    oldest = it;
            if (oldest == pictures.end()) return;
            pictures.erase(oldest);
        }
    }
};

/* Never destroyed: an exit without the shutdown must not destroy a running thread. */
State &state()
{
    static State *const s = new State;
    return *s;
}

bool drawPicture(Suits &suits, uint32_t key, const Job &job, std::vector<uint8_t> &rgba)
{
    try {
        Canvas canvas;
        const bool costume = (key & 0x40000000u) != 0u;
        if (!(costume ? drawCostume(job, canvas) : (key & 0x10000u) != 0u ? drawAccessory(suits, job, key & 0xffffu, canvas)
                : drawSuit(suits, job, key & 0xffffu, canvas))) return false;
        rgba = resolve(canvas);
        if (!costume && (key & 0x10000u) != 0u) /* black glasses would not show on the dark tile */
            for (size_t i = 0u; i < rgba.size(); i += 4u) {
                static constexpr unsigned backdrop[3] = {150u, 160u, 180u};
                const unsigned alpha = rgba[i + 3u];
                for (unsigned c = 0u; c < 3u; ++c)
                    rgba[i + c] = static_cast<uint8_t>((rgba[i + c] * alpha + backdrop[c] * (255u - alpha)) / 255u);
                rgba[i + 3u] = 255u;
            }
        return true;
    } catch (const std::exception &) { /* out of memory */
        return false;
    }
}

void work()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
    State &s = state();
    Suits suits;
    std::unique_lock<std::mutex> guard(s.lock);
    for (;;) {
        uint32_t key = 0u;
        s.wake.wait(guard, [&] { return s.stop || (key = s.next()) != 0u; });
        if (s.stop) return;
        const Job job = s.pictures[key].job;
        guard.unlock();
        std::vector<uint8_t> rgba;
        const bool ok = drawPicture(suits, key, job, rgba);
        if (!ok) std::fprintf(stderr, "recomp costume picture: cannot draw %08x\n", key);
        guard.lock();
        Picture &picture = s.pictures[key]; /* added again if it was dropped meanwhile */
        picture.state = ok ? RECOMP_COSTUME_PICTURE_READY : RECOMP_COSTUME_PICTURE_FAILED;
        picture.rgba = std::move(rgba);
        picture.job = {};
        picture.used = ++s.clock;
        s.evict();
    }
}

/* ---- Guest reads (game thread) -------------------------------------------------- */

void addMaterials(uint32_t list, std::vector<uint8_t> &out)
{
    for (uint32_t i = 0u; list != 0u && i < kMaterialRecords; ++i, list += kMaterialRecord) {
        if (*recomp_memory(list, 1u) == 0xffu) return;
        const uint8_t *record = recomp_memory(list, kMaterialRecord);
        out.insert(out.end(), record, record + kMaterialRecord);
    }
}

Job makeJob(uint32_t key)
{
    Job job;
    const uint32_t character = key >> 24 & 0x3fu, id = key & 0xffu;
    if (character >= CHARACTERS) return job;
    const uint32_t skeleton = *recomp_memory_u32(SKELETONS + character * 4u);
    for (uint32_t b = 0u; skeleton != 0u && b < kSkeletonBones; ++b)
        std::memcpy(&job.skeleton[b], recomp_memory(skeleton + b * 16u, sizeof(Vec3)), sizeof(Vec3));
    if ((key & 0x40000000u) == 0u) {
        if ((key & 0x10000u) == 0u) {
            recomp_costume_menu_item_id(key & 0xffffu, job.suitGirl, &job.suitId);
            return job;
        }
        int girl, kind;
        int16_t accessory;
        if (recomp_accessory_item(key & 0xffffu, &girl, &kind, &accessory) != nullptr && girl >= 0) {
            std::snprintf(job.suitGirl, sizeof job.suitGirl, "%s", recomp_costume_girl_names[girl]);
            job.suitId = static_cast<uint32_t>(accessory);
        }
        return job;
    }

    addMaterials(GAME_MATERIALS, job.materials);
    addMaterials(*recomp_memory_u32(FIGHTER_MATERIALS + character * 4u), job.materials);
    uint32_t files = 0u;
    char stem[24] = "";
    if (id >= RECOMP_EXTRA_COSTUME_FIRST) {
        const char *extra = recomp_extra_costume_stem(character, id);
        std::snprintf(stem, sizeof stem, "%s", extra != nullptr ? extra : "missing");
    } else {
        const uint32_t pairs = *recomp_memory_u32(FILE_PAIRS + character * 8u);
        if (pairs != 0u) files = *recomp_memory_u32(pairs + id * 4u);
        /* extra_costumes.c gives a replaced costume file IDs of its own. */
        if ((files & 0xffffu) >= kDiscFileCount) std::snprintf(stem, sizeof stem, "r%02u", id);
    }
    for (const bool model : {true, false}) {
        Source &source = model ? job.xpr : job.cat;
        const uint16_t file = static_cast<uint16_t>(model ? files : files >> 16);
        char path[1100];
        if (recomp_christie_costume_file(file, path, sizeof path)) {
            source.path = path;
        } else if (stem[0] != '\0') {
            std::snprintf(path, sizeof path, "costumes/%02u/%s.%s", character, stem, model ? "xpr" : "cat");
            const char *replacement = recomp_mod_replacement(path);
            source.path = replacement != nullptr ? replacement : path; /* a key does not open: the picture fails */
        } else if (file < kDiscFileCount) {
            const uint8_t *place = recomp_memory(DISC_FILES + file * 4u, 4u);
            source.partition = place[0];
            source.entry = static_cast<uint16_t>(place[2] | place[3] << 8);
        }
    }
    return job;
}

} // namespace

void recomp_costume_picture_want(unsigned side, const uint32_t *keys, unsigned count)
{
    State &s = state();
    if (side >= std::size(s.wanted)) return;
    count = keys != nullptr ? std::min<unsigned>(count, RECOMP_COSTUME_PICTURE_WANTED) : 0u;
    {
        const std::lock_guard<std::mutex> guard(s.lock);
        if (std::equal(keys, keys + count, s.wanted[side].begin(), s.wanted[side].end())) return;
        s.wanted[side].assign(keys, keys + count);
        for (const uint32_t key : s.wanted[side]) {
            if (key == 0u) continue;
            const auto [found, added] = s.pictures.try_emplace(key);
            if (added) found->second.job = makeJob(key);
            found->second.used = ++s.clock;
        }
        /* A failed picture is dropped too, so coming back to it tries again. */
        for (auto it = s.pictures.begin(); it != s.pictures.end();)
            it = it->second.state != RECOMP_COSTUME_PICTURE_READY && !s.isWanted(it->first)
                ? s.pictures.erase(it) : std::next(it);
        s.evict();
        if (s.next() == 0u) return;
        if (!s.worker.joinable()) {
            s.stop = false;
            try {
                s.worker = std::thread(work);
            } catch (const std::system_error &) { /* the figures stay plain; the next frame tries again */
                s.wanted[side].clear();
                return;
            }
        }
    }
    s.wake.notify_one();
}

RecompCostumePictureState recomp_costume_picture_copy(uint32_t key, uint8_t *rgba)
{
    State &s = state();
    const std::lock_guard<std::mutex> guard(s.lock);
    const auto found = s.pictures.find(key);
    if (found == s.pictures.end()) return RECOMP_COSTUME_PICTURE_PENDING;
    if (found->second.state == RECOMP_COSTUME_PICTURE_READY) {
        std::memcpy(rgba, found->second.rgba.data(), RECOMP_COSTUME_PICTURE_BYTES);
        found->second.used = ++s.clock;
    }
    return found->second.state;
}

void recomp_costume_picture_shutdown(void)
{
    State &s = state();
    if (!s.worker.joinable()) return;
    {
        const std::lock_guard<std::mutex> guard(s.lock);
        s.stop = true;
    }
    s.wake.notify_one();
    s.worker.join();
    const std::lock_guard<std::mutex> guard(s.lock);
    for (auto &keys : s.wanted) keys.clear(); /* so the same list starts the thread again */
}
