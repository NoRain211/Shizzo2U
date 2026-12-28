# SPDX-License-Identifier: GPL-3.0-or-later
"""Material maps for costume textures: the names and DDS files the presenter
reads from a mod's materials/ folder (recomp-runtime/texture_pack.h).

A map is named for the diffuse texture as the game uploads it:
<width>x<height>_<key>_<FORMAT>_n.dds for the normal map and _s.dds for the
specular map, where key is texture_key() of the diffuse's level 0 bytes.
"""

import struct

_MASK = (1 << 64) - 1
_K0 = 0x9E3779B97F4A7C15
_K1 = 0xE7037ED1A0B428DB
_PALETTE_BYTES = 256 * 4
FORMATS = {0x06: "A8R8G8B8", 0x0B: "P8", 0x0C: "DXT1", 0x0E: "DXT3", 0x0F: "DXT5"}


def _mix(a, b):
    product = a * b
    return (product ^ (product >> 64)) & _MASK


def _hash(data, seed=1469598103934665603):
    """texture_pack.cpp's Hash."""
    state = seed ^ _K0
    size = len(data)
    at = 0
    while at + 16 <= size:
        x = int.from_bytes(data[at:at + 8], "little")
        y = int.from_bytes(data[at + 8:at + 16], "little")
        state = _mix(x ^ _K1, y ^ state)
        at += 16
    rest = size - at
    if rest:
        if rest >= 8:
            x = int.from_bytes(data[at:at + 8], "little")
            y = int.from_bytes(data[size - 8:], "little")
        else:
            x = int.from_bytes(data[at:], "little")
            y = 0
        state = _mix(x ^ _K1, y ^ state ^ rest)
    return _mix(state ^ _K0, size ^ _K1)


def level0_bytes(format_byte, width, height):
    """The guest's level 0 byte count, the key's input."""
    if format_byte not in FORMATS or not (0 < width <= 16384 and 0 < height <= 16384):
        raise ValueError(f"no material key for format 0x{format_byte:02x} at {width}x{height}")
    if format_byte in (0x0C, 0x0E, 0x0F):
        return max(1, (width + 3) // 4) * max(1, (height + 3) // 4) * (8 if format_byte == 0x0C else 16)
    return width * height * (1 if format_byte == 0x0B else 4)


def texture_key(format_byte, width, height, level0, palette=None):
    """recomp_texture_pack_key: level0 is the texture's guest bytes from its
    first level on (swizzled for A8R8G8B8 and P8, blocks for DXT); a P8
    texture also hashes its 256-colour palette."""
    size = level0_bytes(format_byte, width, height)
    if len(level0) < size:
        raise ValueError(f"level 0 needs {size} bytes, got {len(level0)}")
    key = _hash(bytes(level0[:size]), _hash(struct.pack("<3I", format_byte, width, height)))
    if format_byte == 0x0B and palette is not None:
        if len(palette) < _PALETTE_BYTES:
            raise ValueError("a P8 palette is 1024 bytes")
        key = _hash(bytes(palette[:_PALETTE_BYTES]), key)
    return key or 1


def file_name(format_byte, width, height, key, kind):
    """kind 'n' names the normal map, 's' the specular map."""
    if kind not in ("n", "s"):
        raise ValueError("kind is 'n' or 's'")
    return f"{width}x{height}_{key:016x}_{FORMATS[format_byte]}_{kind}.dds"


def make_dds(fourcc_or_format, width, height, levels):
    """A DDS file: 'DXT1', 'DXT3' or 'DXT5' blocks, or 'BGRA8' rows; levels
    holds each mip level's bytes, level 0 first."""
    if not levels or not (0 < width <= 16384 and 0 < height <= 16384):
        raise ValueError("a DDS needs a size and at least one level")
    compressed = fourcc_or_format in ("DXT1", "DXT3", "DXT5")
    if not compressed and fourcc_or_format != "BGRA8":
        raise ValueError(f"unknown DDS format {fourcc_or_format!r}")
    w, h = width, height
    for i, level in enumerate(levels):
        if compressed:
            need = max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * (8 if fourcc_or_format == "DXT1" else 16)
        else:
            need = w * h * 4
        if len(level) != need:
            raise ValueError(f"level {i} is {len(level)} bytes, {need} expected")
        w, h = max(1, w // 2), max(1, h // 2)
    header = bytearray(128)
    flags = 0x1007 | 0x20000 | (0x80000 if compressed else 0x8)
    pitch = len(levels[0]) if compressed else width * 4
    caps = 0x1000 | (0x400008 if len(levels) > 1 else 0)
    struct.pack_into("<4s7I", header, 0, b"DDS ", 124, flags, height, width, pitch, 0, len(levels))
    if compressed:
        struct.pack_into("<2I4s", header, 76, 32, 0x4, fourcc_or_format.encode())
    else:
        struct.pack_into("<2I4x5I", header, 76, 32, 0x41, 32, 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
    struct.pack_into("<I", header, 108, caps)
    return bytes(header) + b"".join(levels)
