// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef DOA2U_TEXTURE_PACK_CODEC_H
#define DOA2U_TEXTURE_PACK_CODEC_H

#include "texture_pack.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

/* Texture pack hashing and image codecs (BC blocks, DDS, PNG, guest
   textures). They hold no pack state; texture_pack.cpp owns that. */
namespace recomp_texture_pack_codec {

constexpr uint32_t kMaxSide = 16384u;

uint64_t mix64(uint64_t a, uint64_t b);
uint64_t Hash(const void *data, size_t size, uint64_t seed = 1469598103934665603ull);

uint32_t levelBytes(uint32_t format_byte, uint32_t width, uint32_t height);
std::string pathText(const std::filesystem::path &path);

bool decodeBc(const void *blocks, size_t bytes, uint32_t format_byte, uint32_t width,
    uint32_t height, std::vector<uint8_t> &bgra);
bool readDds(const std::filesystem::path &path, RecompTexturePackImage &image);
bool writeDds(const std::filesystem::path &path, const RecompTexturePackImage &image);
bool readPng(const std::filesystem::path &path, RecompTexturePackImage &image);
bool writePng(const std::filesystem::path &path, const RecompTexturePackImage &image);
bool decodeGuest(const void *guest, size_t guest_bytes, uint32_t format_byte, uint32_t width,
    uint32_t height, uint32_t levels, const void *palette, bool all_levels,
    RecompTexturePackImage &image);

}  // namespace recomp_texture_pack_codec

#endif
