// SPDX-License-Identifier: GPL-3.0-or-later
#include "texture_pack.h"

#include "texture_pack_codec.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <list>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace {

namespace fs = std::filesystem;

using recomp_texture_pack_codec::decodeBc;
using recomp_texture_pack_codec::decodeGuest;
using recomp_texture_pack_codec::Hash;
using recomp_texture_pack_codec::kMaxSide;
using recomp_texture_pack_codec::levelBytes;
using recomp_texture_pack_codec::mix64;
using recomp_texture_pack_codec::pathText;
using recomp_texture_pack_codec::readDds;
using recomp_texture_pack_codec::readPng;
using recomp_texture_pack_codec::writeDds;
using recomp_texture_pack_codec::writePng;

constexpr uint32_t kPaletteBytes = 256u * 4u;
constexpr size_t kKeyDigits = 16u;

const char *formatName(uint32_t format_byte)
{
    switch (format_byte) {
    case 0x06u: return "A8R8G8B8";
    case 0x0bu: return "P8";
    case 0x0cu: return "DXT1";
    case 0x0eu: return "DXT3";
    case 0x0fu: return "DXT5";
    case 0x19u: return "A8";
    case 0x28u: return "V8U8";
    default: return "unknown";
    }
}

/* The formats a pack may replace: those whose host texture keeps the guest's
   colours. shortcut: A8 and V8U8 stay the game's (their host formats are
   A8_UNORM and R8G8_SNORM, so a BGRA replacement would sample wrong);
   include them once a pack can carry those formats. */
bool packedFormat(uint32_t format_byte)
{
    return format_byte == 0x06u || format_byte == 0x0bu || format_byte == 0x0cu ||
        format_byte == 0x0eu || format_byte == 0x0fu;
}

std::string lowerAscii(std::string text)
{
    for (char &c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

/* The file name without its directory and a .png or .dds extension. */
std::string packStem(const std::string &name)
{
    std::string stem = name;
    const size_t slash = stem.find_last_of("/\\");
    if (slash != std::string::npos) stem = stem.substr(slash + 1u);
    const size_t dot = stem.rfind('.');
    if (dot != std::string::npos) {
        const std::string ext = lowerAscii(stem.substr(dot));
        if (ext == ".png" || ext == ".dds") stem.resize(dot);
    }
    return stem;
}


/* ---- State, LRU decoded cache, async dump worker ------------------------ */

constexpr uint64_t kDecodedCacheBudgetBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kDumpQueueBudgetBytes = 64ull * 1024ull * 1024ull;

struct EntryKey {
    uint64_t key = 0u;
    uint32_t kind = RECOMP_TEXTURE_PACK_ALBEDO;
    bool operator==(const EntryKey &other) const { return key == other.key && kind == other.kind; }
};

struct EntryKeyHash {
    size_t operator()(const EntryKey &k) const
    {
        return static_cast<size_t>(mix64(k.key, static_cast<uint64_t>(k.kind) + 0x9e3779b97f4a7c15ull));
    }
};

struct IndexedFile {
    fs::path path;
    fs::file_time_type mtime{};
    uintmax_t size = 0u;
    bool is_dds = false;
};

struct CachedImage {
    EntryKey key;
    uint64_t bytes = 0u;
    RecompTexturePackImage image;
};

struct DumpJob {
    uint64_t key = 0u;
    uint32_t format_byte = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t levels = 0u;
    bool dds = false;
    bool has_palette = false;
    fs::path directory;
    std::vector<uint8_t> guest;
    uint8_t palette[kPaletteBytes]{};
};

uint64_t imageBytes(const RecompTexturePackImage &image)
{
    uint64_t total = 0u;
    for (const RecompTexturePackLevel &level : image.levels) total += level.bytes.size();
    return total;
}

uint32_t sidecarBit(RecompTexturePackKind kind)
{
    switch (kind) {
    case RECOMP_TEXTURE_PACK_NORMAL: return RECOMP_TEXTURE_SIDECAR_NORMAL;
    case RECOMP_TEXTURE_PACK_ROUGHNESS: return RECOMP_TEXTURE_SIDECAR_ROUGHNESS;
    case RECOMP_TEXTURE_PACK_ORM: return RECOMP_TEXTURE_SIDECAR_ORM;
    case RECOMP_TEXTURE_PACK_EMISSIVE: return RECOMP_TEXTURE_SIDECAR_EMISSIVE;
    default: return 0u;
    }
}

const char *kindTag(RecompTexturePackKind kind)
{
    switch (kind) {
    case RECOMP_TEXTURE_PACK_NORMAL: return "normal";
    case RECOMP_TEXTURE_PACK_ROUGHNESS: return "roughness";
    case RECOMP_TEXTURE_PACK_ORM: return "orm";
    case RECOMP_TEXTURE_PACK_EMISSIVE: return "emissive";
    default: return "albedo";
    }
}

struct State {
    fs::path replacement;
    fs::path dumps;
    std::atomic<bool> replacing{false};
    std::atomic<bool> has_sidecars{false};
    std::atomic<bool> dumping{false};
    std::atomic<bool> frame_dumping{false};
    std::atomic<bool> reload_requested{false};
    std::atomic<bool> frame_dump_requested{false};
    std::atomic<uint32_t> generation{1u};
    bool configured = false;
    bool dds = false;
    uint32_t frame_dump_at = 0u;
    uint32_t active_frame_present = 0u;
    fs::path active_frame_dir;
    size_t active_frame_count = 0u;
    std::unordered_map<EntryKey, IndexedFile, EntryKeyHash> files;
    std::unordered_set<EntryKey, EntryKeyHash> failed;
    std::unordered_set<EntryKey, EntryKeyHash> logged;
    std::unordered_set<uint64_t> dumped;
    std::unordered_set<uint64_t> frame_dumped;

    /* Decoded image LRU cache (MRU at front, LRU at back). */
    std::list<CachedImage> cache_lru;
    std::unordered_map<EntryKey, std::list<CachedImage>::iterator, EntryKeyHash> cache_map;
    uint64_t cache_bytes = 0u;
    std::mutex lock;

    /* Async dump worker thread. */
    std::mutex dump_lock;
    std::condition_variable dump_cv;
    std::condition_variable dump_room_cv;
    std::condition_variable dump_idle_cv;
    std::deque<DumpJob> dump_queue;
    uint64_t dump_queue_bytes = 0u;
    bool dump_busy = false;
    bool dump_stop = false;
    std::thread dump_thread;

    ~State()
    {
        stopDumpWorker();
    }

    void ensureDumpWorkerLocked()
    {
        if (dump_thread.joinable()) return;
        dump_stop = false;
        dump_thread = std::thread([this]() { dumpLoop(); });
    }

    void stopDumpWorker()
    {
        {
            std::lock_guard<std::mutex> g(dump_lock);
            dump_stop = true;
        }
        dump_cv.notify_all();
        if (dump_thread.joinable()) dump_thread.join();
    }

    void flushDumps()
    {
        std::unique_lock<std::mutex> g(dump_lock);
        dump_idle_cv.wait(g, [this]() { return dump_queue.empty() && !dump_busy; });
    }

    static void writeDump(const DumpJob &job)
    {
        RecompTexturePackImage image;
        if (!decodeGuest(job.guest.data(), job.guest.size(), job.format_byte, job.width,
                job.height, job.levels, job.has_palette ? job.palette : nullptr, job.dds, image)) {
            std::fprintf(stderr, "recomp texture pack: %016llx did not decode for dumping\n",
                static_cast<unsigned long long>(job.key));
        } else {
            std::error_code dir_error;
            fs::create_directories(job.directory, dir_error);
            const std::string name = recomp_texture_pack_file_name(job.format_byte,
                job.width, job.height, job.key, job.dds ? "dds" : "png");
            const fs::path path = job.directory / fs::u8path(name);
            const bool ok = job.dds ? writeDds(path, image) : writePng(path, image);
            std::fprintf(stderr, "recomp texture pack: %s %s\n",
                ok ? "dumped" : "could not dump", pathText(path).c_str());
        }
    }

    void dumpLoop()
    {
        for (;;) {
            DumpJob job;
            {
                std::unique_lock<std::mutex> g(dump_lock);
                dump_cv.wait(g, [this]() { return dump_stop || !dump_queue.empty(); });
                if (dump_queue.empty()) {
                    if (dump_stop) break;
                    continue;
                }
                job = std::move(dump_queue.front());
                dump_queue.pop_front();
                const uint64_t bytes = job.guest.size() + (job.has_palette ? kPaletteBytes : 0u);
                dump_queue_bytes = dump_queue_bytes >= bytes ? dump_queue_bytes - bytes : 0u;
                dump_busy = true;
            }
            dump_room_cv.notify_all();
            try {
                writeDump(job);
            } catch (const std::exception &failure) {
                std::fprintf(stderr, "recomp texture pack: could not dump %016llx: %s\n",
                    static_cast<unsigned long long>(job.key), failure.what());
            }
            {
                std::lock_guard<std::mutex> g(dump_lock);
                dump_busy = false;
                if (dump_queue.empty()) dump_idle_cv.notify_all();
            }
        }
    }

    void evictCacheLocked(const EntryKey &key)
    {
        const auto it = cache_map.find(key);
        if (it == cache_map.end()) return;
        cache_bytes = cache_bytes >= it->second->bytes ? cache_bytes - it->second->bytes : 0u;
        cache_lru.erase(it->second);
        cache_map.erase(it);
    }

    void clearCacheLocked()
    {
        cache_map.clear();
        cache_lru.clear();
        cache_bytes = 0u;
    }

    void putCacheLocked(const EntryKey &key, const RecompTexturePackImage &img)
    {
        const uint64_t bytes = imageBytes(img);
        if (bytes == 0u || bytes > kDecodedCacheBudgetBytes) return;
        evictCacheLocked(key);
        while (cache_bytes + bytes > kDecodedCacheBudgetBytes && !cache_lru.empty()) {
            const EntryKey victim = cache_lru.back().key;
            evictCacheLocked(victim);
        }
        std::list<CachedImage> added(1);
        CachedImage &entry = added.front();
        entry.key = key;
        entry.bytes = bytes;
        entry.image = img;
        cache_map[key] = added.begin();  // may throw, so join the list only after it
        cache_lru.splice(cache_lru.begin(), added);
        cache_bytes += bytes;
    }
};

State &state()
{
    static State value;
    return value;
}

enum class ScanStatus { Complete, Partial, Failed };

/* Walks s.replacement, skipping unreadable subfolders so readable siblings
   still load. A partial scan commits what it read when nothing is loaded yet
   (startup or reload from empty), but keeps existing files untouched otherwise. */
ScanStatus scanReplacementLocked(State &s, size_t &albedo_count, size_t &sidecar_count)
{
    std::unordered_map<EntryKey, IndexedFile, EntryKeyHash> scanned;
    std::error_code error;
    bool had_error = false;
    const fs::file_type folder = fs::status(s.replacement, error).type();
    if (folder == fs::file_type::none) return ScanStatus::Failed;  // there, but not readable
    if (folder == fs::file_type::directory) {
        std::vector<fs::path> pending{s.replacement};
        while (!pending.empty()) {
            const fs::path dir = std::move(pending.back());
            pending.pop_back();
            error.clear();
            fs::directory_iterator it(dir, error);
            if (error) {
                if (dir == s.replacement) return ScanStatus::Failed;
                had_error = true;
                continue;
            }
            const fs::directory_iterator end;
            for (; !error && it != end; it.increment(error)) {
                std::error_code file_error;
                // One bad entry (a dangling link, a file just deleted) is not an unreadable folder.
                if (!it->is_symlink(file_error) && it->is_directory(file_error)) {
                    pending.push_back(it->path());
                    continue;
                }
                if (!it->is_regular_file(file_error) || file_error) continue;
                const std::string extension = lowerAscii(it->path().extension().u8string());
                if (extension != ".png" && extension != ".dds") continue;
                const std::string stem = it->path().stem().u8string();
                const uint64_t key = recomp_texture_pack_key_in_name(stem);
                if (key == 0u) continue;
                const RecompTexturePackKind kind = recomp_texture_pack_kind_in_name(stem);
                IndexedFile meta;
                meta.path = it->path();
                meta.mtime = it->last_write_time(file_error);
                if (file_error) meta.mtime = {};
                file_error.clear();
                meta.size = it->file_size(file_error);
                if (file_error) meta.size = 0u;
                meta.is_dds = (extension == ".dds");
                const EntryKey ek{key, static_cast<uint32_t>(kind)};
                auto existing = scanned.find(ek);
                if (existing == scanned.end()) {
                    scanned.emplace(ek, std::move(meta));
                } else {
                    /* When both .png and .dds exist for the same key/kind, prefer the newer edit
                       (breaking ties in favor of .dds for authored mips / BC7). */
                    const bool newer = meta.mtime > existing->second.mtime;
                    const bool tie_dds = meta.mtime == existing->second.mtime &&
                        meta.is_dds && !existing->second.is_dds;
                    if (newer || tie_dds) existing->second = std::move(meta);
                }
            }
            if (error) had_error = true;
        }
        if (had_error && (scanned.empty() || !s.files.empty())) return ScanStatus::Failed;
    }

    albedo_count = 0u;
    sidecar_count = 0u;
    for (const auto &kv : scanned) {
        const auto kind = static_cast<RecompTexturePackKind>(kv.first.kind);
        if (kind == RECOMP_TEXTURE_PACK_ALBEDO) {
            ++albedo_count;
        } else {
            ++sidecar_count;
        }
    }

    s.clearCacheLocked();
    s.files = std::move(scanned);
    s.failed.clear();
    s.logged.clear();
    s.replacing.store(albedo_count != 0u, std::memory_order_release);
    s.has_sidecars.store(sidecar_count != 0u, std::memory_order_release);
    s.generation.fetch_add(1u, std::memory_order_acq_rel);
    return had_error ? ScanStatus::Partial : ScanStatus::Complete;
}

}  // namespace

bool recomp_texture_pack_read_png(const std::string &path, RecompTexturePackImage &out)
{
    return readPng(fs::u8path(path), out);
}

void recomp_texture_pack_configure(const std::string &textures_folder)
{
    State &s = state();
    s.flushDumps();
    std::lock_guard<std::mutex> lock(s.lock);
    const fs::path root = fs::u8path(textures_folder);
    s.replacement = root / "replacement";
    s.dumps = root / "dumps";
    s.configured = !textures_folder.empty();
    s.clearCacheLocked();
    s.files.clear();
    s.failed.clear();
    s.logged.clear();
    s.replacing.store(false, std::memory_order_release);
    s.has_sidecars.store(false, std::memory_order_release);
    s.dumped.clear();
    s.frame_dumped.clear();
    s.reload_requested.store(false, std::memory_order_relaxed);
    s.frame_dump_requested.store(false, std::memory_order_relaxed);
    s.frame_dumping.store(false, std::memory_order_release);
    s.active_frame_present = 0u;
    s.active_frame_dir.clear();
    s.active_frame_count = 0u;

    bool dumping = false;
    s.dds = false;
    if (const char *dump = std::getenv("RECOMP_TEXTURE_DUMP"); dump != nullptr) {
        if (std::strcmp(dump, "png") == 0) {
            dumping = true;
        } else if (std::strcmp(dump, "dds") == 0) {
            dumping = true;
            s.dds = true;
        }
    }
    s.frame_dump_at = 0u;
    if (const char *at = std::getenv("RECOMP_TEXTURE_FRAME_AT"); at != nullptr && at[0] != '\0') {
        char *end = nullptr;
        const unsigned long parsed = std::strtoul(at, &end, 10);
        if (end != at && *end == '\0' && parsed > 0ul && parsed <= 0xfffffffful)
            s.frame_dump_at = static_cast<uint32_t>(parsed);
    }

    size_t albedo_count = 0u, sidecar_count = 0u;
    const ScanStatus scan = scanReplacementLocked(s, albedo_count, sidecar_count);
    std::error_code error;
    if (dumping) fs::create_directories(s.dumps, error);
    s.dumping.store(dumping, std::memory_order_release);
    const char *dump_note = dumping ? (s.dds ? ", dumping DDS" : ", dumping PNG") : "";
    if (scan == ScanStatus::Failed) {
        s.generation.fetch_add(1u, std::memory_order_acq_rel);  // the old files are gone all the same
        std::fprintf(stderr, "recomp texture pack: cannot read %s%s\n",
            pathText(s.replacement).c_str(), dump_note);
    } else {
        std::fprintf(stderr, "recomp texture pack: %zu replacement + %zu material image(s) in %s%s%s\n",
            albedo_count, sidecar_count, pathText(s.replacement).c_str(),
            scan == ScanStatus::Partial ? " (incomplete: skipped unreadable folder)" : "",
            dump_note);
    }
}

bool recomp_texture_pack_replacing()
{
    return state().replacing.load(std::memory_order_acquire);
}

bool recomp_texture_pack_has_sidecars()
{
    return state().has_sidecars.load(std::memory_order_acquire);
}

bool recomp_texture_pack_dumping()
{
    return state().dumping.load(std::memory_order_acquire);
}

bool recomp_texture_pack_frame_dumping()
{
    return state().frame_dumping.load(std::memory_order_acquire);
}

bool recomp_texture_pack_active()
{
    const State &s = state();
    return s.replacing.load(std::memory_order_acquire) ||
        s.has_sidecars.load(std::memory_order_acquire) ||
        s.dumping.load(std::memory_order_acquire) ||
        s.frame_dumping.load(std::memory_order_acquire);
}

uint32_t recomp_texture_pack_generation()
{
    return state().generation.load(std::memory_order_acquire);
}

float recomp_texture_pack_normal_strength()
{
    if (const char *env = std::getenv("RECOMP_TEXTURE_NORMAL_STRENGTH"); env != nullptr && env[0] != '\0') {
        char *end = nullptr;
        const float value = std::strtof(env, &end);
        if (end != env && std::isfinite(value)) return std::clamp(value, 0.0f, 2.0f);
    }
    return 1.0f;
}

void recomp_texture_pack_request_reload()
{
    state().reload_requested.store(true, std::memory_order_release);
}

bool recomp_texture_pack_reload()
{
    State &s = state();
    std::lock_guard<std::mutex> lock(s.lock);
    if (!s.configured) return false;
    size_t albedo_count = 0u, sidecar_count = 0u;
    const ScanStatus scan = scanReplacementLocked(s, albedo_count, sidecar_count);
    if (scan == ScanStatus::Failed) {
        std::fprintf(stderr, "recomp texture pack: cannot read %s; keeping the loaded files\n",
            pathText(s.replacement).c_str());
        return false;
    }
    if (scan == ScanStatus::Partial) {
        std::fprintf(stderr, "recomp texture pack: partially reloaded %zu replacement + %zu material image(s) from %s (gen %u); skipped unreadable folder\n",
            albedo_count, sidecar_count, pathText(s.replacement).c_str(),
            s.generation.load(std::memory_order_relaxed));
        return false;
    }
    std::fprintf(stderr, "recomp texture pack: reloaded %zu replacement + %zu material image(s) from %s (gen %u)\n",
        albedo_count, sidecar_count, pathText(s.replacement).c_str(),
        s.generation.load(std::memory_order_relaxed));
    return true;
}

bool recomp_texture_pack_consume_reload_request()
{
    State &s = state();
    if (!s.reload_requested.exchange(false, std::memory_order_acq_rel)) return false;
    return recomp_texture_pack_reload();
}

void recomp_texture_pack_request_frame_dump()
{
    state().frame_dump_requested.store(true, std::memory_order_release);
}

void recomp_texture_pack_begin_frame(uint32_t present)
{
    State &s = state();
    const bool requested = s.frame_dump_requested.exchange(false, std::memory_order_acq_rel);
    std::lock_guard<std::mutex> lock(s.lock);
    if (!s.configured) {
        s.frame_dumping.store(false, std::memory_order_release);
        return;
    }
    const bool scheduled = (s.frame_dump_at != 0u && present == s.frame_dump_at);
    if (!requested && !scheduled) {
        s.frame_dumping.store(false, std::memory_order_release);
        return;
    }
    if (scheduled) s.frame_dump_at = 0u;
    s.active_frame_present = present;
    std::error_code dir_error;
    // Every run counts frames from 0, so an earlier run may own the name.
    const std::string name = "frame-" + std::to_string(present);
    s.active_frame_dir = s.dumps / fs::u8path(name);
    for (unsigned n = 2u; fs::exists(s.active_frame_dir, dir_error); ++n)
        s.active_frame_dir = s.dumps / fs::u8path(name + "-" + std::to_string(n));
    s.active_frame_count = 0u;
    s.frame_dumped.clear();
    fs::create_directories(s.active_frame_dir, dir_error);
    s.frame_dumping.store(true, std::memory_order_release);
}

void recomp_texture_pack_end_frame()
{
    State &s = state();
    if (!s.frame_dumping.exchange(false, std::memory_order_acq_rel)) return;
    std::lock_guard<std::mutex> lock(s.lock);
    std::fprintf(stderr, "recomp texture pack: queued %zu frame-%u texture(s) into %s\n",
        s.active_frame_count, s.active_frame_present, pathText(s.active_frame_dir).c_str());
    s.frame_dumped.clear();
    s.active_frame_count = 0u;
}

void recomp_texture_pack_flush_dumps()
{
    state().flushDumps();
}

uint32_t recomp_texture_pack_level0_bytes(uint32_t format_byte, uint32_t width,
    uint32_t height)
{
    if (!packedFormat(format_byte) || width == 0u || height == 0u || width > kMaxSide ||
        height > kMaxSide) return 0u;
    return levelBytes(format_byte, width, height);
}

uint64_t recomp_texture_pack_key(uint32_t format_byte, uint32_t width, uint32_t height,
    const void *level0, size_t level0_bytes, const void *palette)
{
    if (!packedFormat(format_byte) || width == 0u || height == 0u || level0 == nullptr) return 0u;
    const uint32_t shape[3] = {format_byte, width, height};
    uint64_t key = Hash(level0, level0_bytes, Hash(shape, sizeof shape));
    if (format_byte == 0x0bu && palette != nullptr) key = Hash(palette, kPaletteBytes, key);
    return key != 0u ? key : 1u;
}

uint32_t recomp_texture_pack_sidecar_mask(uint64_t key)
{
    State &s = state();
    if (key == 0u || !s.has_sidecars.load(std::memory_order_acquire)) return 0u;
    std::lock_guard<std::mutex> lock(s.lock);
    uint32_t mask = 0u;
    for (RecompTexturePackKind kind : {RECOMP_TEXTURE_PACK_NORMAL, RECOMP_TEXTURE_PACK_ROUGHNESS,
             RECOMP_TEXTURE_PACK_ORM, RECOMP_TEXTURE_PACK_EMISSIVE}) {
        const EntryKey ek{key, static_cast<uint32_t>(kind)};
        if (s.files.count(ek) != 0u && s.failed.count(ek) == 0u) mask |= sidecarBit(kind);
    }
    return mask;
}

bool recomp_texture_pack_find_kind(uint64_t key, RecompTexturePackKind kind,
    RecompTexturePackImage &out)
{
    State &s = state();
    const EntryKey ek{key, static_cast<uint32_t>(kind)};
    IndexedFile meta;
    {
        std::lock_guard<std::mutex> lock(s.lock);
        const auto it = s.files.find(ek);
        if (it == s.files.end() || s.failed.count(ek) != 0u) return false;
        meta = it->second;
        const auto cached = s.cache_map.find(ek);
        if (cached != s.cache_map.end()) {
            s.cache_lru.splice(s.cache_lru.begin(), s.cache_lru, cached->second);
            out = cached->second->image;
            return true;
        }
    }
    RecompTexturePackImage image;
    const bool ok = meta.is_dds ? readDds(meta.path, image) : readPng(meta.path, image);
    if (!ok) {
        std::lock_guard<std::mutex> lock(s.lock);
        if (s.failed.insert(ek).second) {
            std::fprintf(stderr, "recomp texture pack: %s did not load; skipped until reload\n",
                pathText(meta.path).c_str());
        }
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(s.lock);
        if (s.logged.insert(ek).second) {
            std::fprintf(stderr, "recomp texture pack: %s replaces %016llx (%s)\n",
                pathText(meta.path).c_str(), static_cast<unsigned long long>(key), kindTag(kind));
        }
        const auto it = s.files.find(ek);
        if (it != s.files.end() && it->second.path == meta.path &&
            it->second.mtime == meta.mtime && it->second.size == meta.size) {
            s.putCacheLocked(ek, image);
        }
    }
    out = std::move(image);
    return true;
}

bool recomp_texture_pack_find(uint64_t key, RecompTexturePackImage &out)
{
    return recomp_texture_pack_find_kind(key, RECOMP_TEXTURE_PACK_ALBEDO, out);
}

void recomp_texture_pack_reject_kind(uint64_t key, RecompTexturePackKind kind)
{
    State &s = state();
    const EntryKey ek{key, static_cast<uint32_t>(kind)};
    std::lock_guard<std::mutex> lock(s.lock);
    s.evictCacheLocked(ek);
    if (s.failed.insert(ek).second) {
        std::fprintf(stderr, "recomp texture pack: %016llx (%s) did not upload; skipped until reload\n",
            static_cast<unsigned long long>(key), kindTag(kind));
    }
}

void recomp_texture_pack_reject(uint64_t key)
{
    recomp_texture_pack_reject_kind(key, RECOMP_TEXTURE_PACK_ALBEDO);
}

void recomp_texture_pack_dump(uint64_t key, uint32_t format_byte, uint32_t width,
    uint32_t height, uint32_t levels, const void *guest, size_t guest_bytes,
    const void *palette)
{
    State &s = state();
    const bool continuous = s.dumping.load(std::memory_order_acquire);
    const bool frame = s.frame_dumping.load(std::memory_order_acquire);
    if ((!continuous && !frame) || key == 0u || guest == nullptr || guest_bytes == 0u ||
        !packedFormat(format_byte)) return;

    std::vector<fs::path> targets;
    bool dds = false;
    {
        std::lock_guard<std::mutex> lock(s.lock);
        dds = s.dds;
        if (s.dumping.load(std::memory_order_relaxed)) {
            const EntryKey albedo{key, RECOMP_TEXTURE_PACK_ALBEDO};
            if (s.files.count(albedo) == 0u && s.dumped.insert(key).second) {
                targets.push_back(s.dumps);
            }
        }
        if (s.frame_dumping.load(std::memory_order_relaxed) && !s.active_frame_dir.empty()) {
            if (s.frame_dumped.insert(key).second) {
                targets.push_back(s.active_frame_dir);
                ++s.active_frame_count;
            }
        }
    }
    if (targets.empty()) return;

    for (const fs::path &dir : targets) {
        const uint64_t job_bytes = guest_bytes + (palette != nullptr ? kPaletteBytes : 0u);
        // Each texture is offered once, so wait for room rather than lose it.
        std::unique_lock<std::mutex> g(s.dump_lock);
        s.dump_room_cv.wait(g, [&] {
            return s.dump_queue.empty() || s.dump_queue_bytes + job_bytes <= kDumpQueueBudgetBytes;
        });
        s.ensureDumpWorkerLocked();
        DumpJob job;
        job.key = key;
        job.format_byte = format_byte;
        job.width = width;
        job.height = height;
        job.levels = levels;
        job.dds = dds;
        job.directory = dir;
        const auto *src = static_cast<const uint8_t *>(guest);
        job.guest.assign(src, src + guest_bytes);
        if (palette != nullptr) {
            job.has_palette = true;
            std::memcpy(job.palette, palette, kPaletteBytes);
        }
        s.dump_queue_bytes += job_bytes;
        s.dump_queue.push_back(std::move(job));
        s.dump_cv.notify_one();
    }
}

bool recomp_texture_pack_decode_bc(const void *blocks, size_t bytes, uint32_t format_byte,
    uint32_t width, uint32_t height, std::vector<uint8_t> &bgra)
{
    return decodeBc(blocks, bytes, format_byte, width, height, bgra);
}

std::string recomp_texture_pack_file_name(uint32_t format_byte, uint32_t width,
    uint32_t height, uint64_t key, const char *extension)
{
    char name[96];
    std::snprintf(name, sizeof name, "%ux%u_%016llx_%s.%s", width, height,
        static_cast<unsigned long long>(key), formatName(format_byte), extension);
    return name;
}

RecompTexturePackKind recomp_texture_pack_kind_in_name(const std::string &name)
{
    const std::string stem = lowerAscii(packStem(name));
    const size_t underscore = stem.rfind('_');
    if (underscore == std::string::npos) return RECOMP_TEXTURE_PACK_ALBEDO;
    const std::string suffix = stem.substr(underscore + 1u);
    if (suffix == "nrm" || suffix == "normal") return RECOMP_TEXTURE_PACK_NORMAL;
    if (suffix == "rough" || suffix == "roughness") return RECOMP_TEXTURE_PACK_ROUGHNESS;
    if (suffix == "orm") return RECOMP_TEXTURE_PACK_ORM;
    if (suffix == "emissive" || suffix == "emit") return RECOMP_TEXTURE_PACK_EMISSIVE;
    return RECOMP_TEXTURE_PACK_ALBEDO;
}

uint64_t recomp_texture_pack_key_in_name(const std::string &name)
{
    const std::string stem = packStem(name);
    size_t start = 0u;
    while (start < stem.size()) {
        const size_t end = std::min(stem.find('_', start), stem.size());
        const std::string part = stem.substr(start, end - start);
        bool hex = part.size() == kKeyDigits;
        for (char c : part) {
            if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
                hex = false;
                break;
            }
        }
        if (hex) return std::strtoull(part.c_str(), nullptr, 16);
        start = end + 1u;
    }
    return 0u;
}
