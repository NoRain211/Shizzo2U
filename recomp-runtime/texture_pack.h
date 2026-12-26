// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_RECOMP_TEXTURE_PACK_H
#define DOA2U_RECOMP_TEXTURE_PACK_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/* Texture packs stay compatible with DOA2U-XBERecomp: an image in
   <textures>/replacement whose name holds a texture's key replaces it, and
   <textures>/dumps gets each texture once for editing. The name is
   <width>x<height>_<16 hex digits>_<FORMAT>.<png|dds>. */

enum RecompTexturePackFormat : uint32_t {
    RECOMP_TEXTURE_PACK_BGRA8 = 0u,
    RECOMP_TEXTURE_PACK_BC1,
    RECOMP_TEXTURE_PACK_BC2,
    RECOMP_TEXTURE_PACK_BC3,
    RECOMP_TEXTURE_PACK_BC7,
};

/* Optional PBR material sidecars share the base texture's 16-hex key and end
   with _nrm/_normal, _rough/_roughness, _orm (R=AO, G=roughness, B=metallic),
   or _emissive/_emit before the extension. */
enum RecompTexturePackKind : uint32_t {
    RECOMP_TEXTURE_PACK_ALBEDO = 0u,
    RECOMP_TEXTURE_PACK_NORMAL,
    RECOMP_TEXTURE_PACK_ROUGHNESS,
    RECOMP_TEXTURE_PACK_ORM,
    RECOMP_TEXTURE_PACK_EMISSIVE,
};

enum RecompTexturePackSidecarBits : uint32_t {
    RECOMP_TEXTURE_SIDECAR_NORMAL = 1u << 0,
    RECOMP_TEXTURE_SIDECAR_ROUGHNESS = 1u << 1,
    RECOMP_TEXTURE_SIDECAR_ORM = 1u << 2,
    RECOMP_TEXTURE_SIDECAR_EMISSIVE = 1u << 3,
};

struct RecompTexturePackLevel {
    std::vector<uint8_t> bytes;
    uint32_t pitch = 0u;  // bytes per row, or per block row for the BC formats
    uint32_t width = 0u;
    uint32_t height = 0u;
};

struct RecompTexturePackImage {
    RecompTexturePackFormat format = RECOMP_TEXTURE_PACK_BGRA8;
    uint32_t width = 0u;
    uint32_t height = 0u;
    /* A PNG has level 0 only; the host makes its mip chain. */
    bool generate_mips = false;
    std::vector<RecompTexturePackLevel> levels;  // level 0 first
};

/* Indexes <textures_folder>/replacement and reads RECOMP_TEXTURE_DUMP
   (png or dds) and RECOMP_TEXTURE_FRAME_AT (<present>). Safe to reconfigure
   in tests; bumped generation invalidates presenter caches. */
void recomp_texture_pack_configure(const std::string &textures_folder);
bool recomp_texture_pack_replacing();
bool recomp_texture_pack_has_sidecars();
bool recomp_texture_pack_dumping();
bool recomp_texture_pack_frame_dumping();
bool recomp_texture_pack_active();
uint32_t recomp_texture_pack_generation();
float recomp_texture_pack_normal_strength();

/* Live hot reload (Ctrl+F12) and single-frame texture dump (Ctrl+Shift+F12 or
   RECOMP_TEXTURE_FRAME_AT). Requests are thread-safe and applied at frame
   boundaries by the presenter. */
void recomp_texture_pack_request_reload();
bool recomp_texture_pack_reload();
bool recomp_texture_pack_consume_reload_request();
void recomp_texture_pack_request_frame_dump();
void recomp_texture_pack_begin_frame(uint32_t present);
void recomp_texture_pack_end_frame();
void recomp_texture_pack_flush_dumps();

/* The guest's level 0 byte count, the key's input: 0 for a format this pack
   does not handle or a side over 16384. */
uint32_t recomp_texture_pack_level0_bytes(uint32_t format_byte, uint32_t width,
    uint32_t height);

/* The key of a guest texture's level 0 bytes, its size and format, and a P8
   texture's 256-colour palette. 0 for a format this pack does not handle. */
uint64_t recomp_texture_pack_key(uint32_t format_byte, uint32_t width, uint32_t height,
    const void *level0, size_t level0_bytes, const void *palette);

/* Bitmask of RecompTexturePackSidecarBits available for key (0 if none). */
uint32_t recomp_texture_pack_sidecar_mask(uint64_t key);

/* True and fills out when the key names a replacement or sidecar image.
   Uses the in-memory decoded LRU cache; a file that fails to load is skipped
   until the next reload. */
bool recomp_texture_pack_find(uint64_t key, RecompTexturePackImage &out);
bool recomp_texture_pack_find_kind(uint64_t key, RecompTexturePackKind kind,
    RecompTexturePackImage &out);

/* Reads a PNG into level 0, B8G8R8A8 rows and generate_mips; false with a
   message on stderr when it cannot. The runtime's own art uses this too. */
bool recomp_texture_pack_read_png(const std::string &path, RecompTexturePackImage &out);

/* The presenter could not create the replacement found for key: use the guest
   texture (or omit the sidecar) until the next reload. */
void recomp_texture_pack_reject(uint64_t key);
void recomp_texture_pack_reject_kind(uint64_t key, RecompTexturePackKind kind);

/* Queues an async dump of the guest texture as PNG or DDS. Continuous dump
   writes once per key to <textures>/dumps (unless replaced); single-frame dump
   writes every distinct key used in the frame to <textures>/dumps/frame-<N>. */
void recomp_texture_pack_dump(uint64_t key, uint32_t format_byte, uint32_t width,
    uint32_t height, uint32_t levels, const void *guest, size_t guest_bytes,
    const void *palette);

/* Decodes BC1, BC2 or BC3 blocks to rows of B8G8R8A8 texels. */
bool recomp_texture_pack_decode_bc(const void *blocks, size_t bytes, uint32_t format_byte,
    uint32_t width, uint32_t height, std::vector<uint8_t> &bgra);

/* The name a dump uses, and the key and material kind in a replacement's name. */
std::string recomp_texture_pack_file_name(uint32_t format_byte, uint32_t width,
    uint32_t height, uint64_t key, const char *extension);
uint64_t recomp_texture_pack_key_in_name(const std::string &name);
RecompTexturePackKind recomp_texture_pack_kind_in_name(const std::string &name);

#endif
