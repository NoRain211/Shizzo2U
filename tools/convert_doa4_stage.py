# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 4 (Xbox 360) stage into a custom stage folder
(stage.xpr, collision.bin, stage.json; docs/stages.md, section 2.1).

AQU, KYR and POL use flat collision fitted to their playable floor meshes.
"""

from __future__ import annotations

import argparse
import base64
import json
import math
import struct
import sys
import zlib
from pathlib import Path
from typing import Dict, List, NamedTuple, Optional, Sequence, Tuple

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from disc_source import open_source  # noqa: E402
import doa4_collision  # noqa: E402
import doa4_vault  # noqa: E402
import doa4_flags  # noqa: E402
import doa4_market_goods  # noqa: E402
import doa4_stage_sounds  # noqa: E402
import inspect_doa4_stage as inspector  # noqa: E402


# Xbox NV2A D3DFORMAT codes used in DOA2U XPR0 TEX descriptors.
XBOX_D3DFMT_A8R8G8B8 = 0x06
XBOX_D3DFMT_DXT1 = 0x0C
XBOX_D3DFMT_DXT3 = 0x0E
XBOX_D3DFMT_DXT5 = 0x0F
XBOX_D3DFMT_V8U8 = 0x28

X360_TO_XBOX_D3DFMT: Dict[int, Tuple[int, int, int]] = {
    # x360_fmt: (xbox_d3dfmt, block_dim, bytes_per_block)
    0x12: (XBOX_D3DFMT_DXT1, 4, 8),
    0x13: (XBOX_D3DFMT_DXT3, 4, 16),
    0x14: (XBOX_D3DFMT_DXT5, 4, 16),
    0x06: (XBOX_D3DFMT_A8R8G8B8, 1, 4),
    0x0A: (XBOX_D3DFMT_V8U8, 1, 2),  # the sea's signed normals
}

X360_FMT_8_8 = 0x0A

# The dojo's wooden floor names a placeholder where DOA4 puts the mirrored room; the wood is in the next slot.
MIRROR_PLACEHOLDERS = {("NY", 698)}

# DOA4's stage shaders by what they do (docs/stages.md, section 4.1). The rest are plain lit ones.
VERTEX_COLOR_SHADERS = {4, 10, 29, 30}
SPECULAR_SHADERS = {2, 12, 23, 32, 34, 35, 40, 41, 42, 52}
SPECULAR_IN_LIGHT_SHADERS = {2, 12, 23}  # the texture darkens the highlight too
# What the last texture is, where it is not one more layer. None: a highlight mask slot left empty.
LAST_TEXTURE_ROLE = {12: 3, 32: None, 34: None, 35: None, 40: 2, 41: 2, 42: 2, 52: 4}
# recomp-runtime/stage_material.h
STAGE_MATERIAL_FLAG = 0x10000
LIT, SPECULAR_IN_LIGHT, ADDITIVE, UNFOGGED, MIRROR, PROJECTOR, RAIN, SEA = 1, 2, 4, 8, 16, 32, 64, 128
WET, FOAM = 0x1000, 0x2000
RIG_SHIFT, SCROLL_SHIFT = 8, 16
LAYER, MASK, RIPPLE, OPACITY, ANIM0, ANIM1 = 1, 2, 5, 6, 7, 8
SECOND_UV = 0x100
ANIM_STEP_SHIFT, ANIM_PHASE_SHIFT = 16, 24


def align_up(value: int, alignment: int) -> int:
    return (value + alignment - 1) & ~(alignment - 1)


def swap_x360_endian(data: bytes, endian_mode: int) -> bytes:
    """Apply Xbox 360 GPUFETCH endian swap (1 = 16-bit, 2 = 32-bit)."""
    if endian_mode == 1:
        out = bytearray(data)
        n = len(out) & ~1
        out[0:n:2], out[1:n:2] = out[1:n:2], out[0:n:2]
        return bytes(out)
    if endian_mode == 2:
        out = bytearray(data)
        n = len(out) & ~3
        for i in range(0, n, 4):
            out[i : i + 4] = out[i : i + 4][::-1]
        return bytes(out)
    return data


def _x360_tiled_offset_2d(x: int, y: int, width: int, log_bpb: int) -> int:
    """Xbox 360 XGAddress2DTiledOffset for 2D tiled surfaces (in elements/blocks)."""
    aligned_width = align_up(width, 32)
    macro = ((x >> 5) + (y >> 5) * (aligned_width >> 5)) << (log_bpb + 7)
    micro = (((x & 7) + ((y & 6) << 2)) << log_bpb)
    offset = macro + ((micro & ~15) << 1) + (micro & 15) + ((y & 8) << (3 + log_bpb)) + ((y & 1) << 4)
    return (((offset & ~511) << 3) + ((offset & 448) << 2) + (offset & 63) +
            ((y & 16) << 7) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> log_bpb


def untile_x360_2d(data: bytes, width: int, height: int, block_dim: int, bpb: int) -> bytes:
    """Untile a 2D Xbox 360 tiled texture into linear order (base mip level)."""
    bw = max(1, (width + block_dim - 1) // block_dim)
    bh = max(1, (height + block_dim - 1) // block_dim)
    log_bpb = int(round(math.log2(bpb)))
    out = bytearray(bw * bh * bpb)
    total_src_blocks = len(data) // bpb

    for y in range(bh):
        row_dst = y * bw * bpb
        for x in range(bw):
            src_idx = _x360_tiled_offset_2d(x, y, bw, log_bpb)
            if src_idx < total_src_blocks:
                s = src_idx * bpb
                d = row_dst + x * bpb
                out[d : d + bpb] = data[s : s + bpb]
    return bytes(out)


def _morton_swizzle_2d(data: bytes, width: int, height: int, bpp: int) -> bytes:
    """Swizzle a linear 2D power-of-two texture into Xbox NV2A Morton Z-order."""
    out = bytearray(width * height * bpp)
    mask_x = width - 1
    mask_y = height - 1
    for y in range(height):
        for x in range(width):
            # Interleave bits of x and y up to min(log2(w), log2(h)), then linear high bits.
            swiz = 0
            bit = 1
            out_bit = 1
            while (bit <= mask_x) or (bit <= mask_y):
                if bit <= mask_x:
                    if x & bit:
                        swiz |= out_bit
                    out_bit <<= 1
                if bit <= mask_y:
                    if y & bit:
                        swiz |= out_bit
                    out_bit <<= 1
                bit <<= 1
            src = (y * width + x) * bpp
            dst = swiz * bpp
            if src + bpp <= len(data) and dst + bpp <= len(out):
                out[dst : dst + bpp] = data[src : src + bpp]
    return bytes(out)


def encode_xbox_d3d8_tex_format(xbox_fmt: int, width: int, height: int, mip_levels: int = 1) -> int:
    """Encode Xbox NV2A D3DTexture.Format dword (matching DOA2U stage_WAL.xpr 0x...2a)."""
    log_w = max(0, min(11, int(round(math.log2(max(1, width))))))
    log_h = max(0, min(11, int(round(math.log2(max(1, height))))))
    mips = max(1, min(15, mip_levels))
    # Bits: [1:0]=DMA(2), [3]=border(1), [7:4]=dims(2) -> 0x2a, [15:8]=fmt, [19:16]=mips, [23:20]=logW, [27:24]=logH
    return (
        0x0000002A
        | ((xbox_fmt & 0xFF) << 8)
        | ((mips & 0xF) << 16)
        | ((log_w & 0xF) << 20)
        | ((log_h & 0xF) << 24)
    )


def unpack_hendec3n(word: int) -> Tuple[float, float, float]:
    """Decode Xbox 360 D3DDECLTYPE_HENDEC3N (signed 11-11-10) into unit normal."""
    x = word & 0x7FF
    if x & 0x400:
        x -= 0x800
    y = (word >> 11) & 0x7FF
    if y & 0x400:
        y -= 0x800
    z = (word >> 22) & 0x3FF
    if z & 0x200:
        z -= 0x400
    return (x / 1023.0, y / 1023.0, z / 511.0)


# DOA2U mesh bindings: normal/UV, normal/two UVs, color/two UVs.
_VERTEX_STRIDE = {0: 32, 2: 40, 3: 32}


def convert_vertex_buffer(
    raw_vb: bytes,
    gd: inspector.GeoDeclInfo,
    uv_index: int = 0,
    second_uv: Optional[int] = None,
    binding: int = 0,
    normal_uv: Optional[int] = None,
) -> bytes:
    """Write positions, normals (or the UV set normal_uv in their place) or colors, and UVs for a mesh binding."""
    stride = gd.vertex_stride
    if stride < 12:
        raise ValueError("Invalid stage vertex stride")
    pos_off = 0
    norm_off: Optional[int] = None
    norm_type = ""
    color_off = None
    coords = {}
    for el in gd.elements:
        if el.usage_name == "POSITION" and el.usage_index == 0:
            pos_off = el.offset
        elif el.usage_name == "NORMAL" and norm_off is None:
            norm_off = el.offset
            norm_type = el.type_name
        elif el.usage_name == "COLOR" and el.usage_index == 0:
            color_off = el.offset
        elif el.usage_name == "TEXCOORD" and el.type_name in ("FLOAT16_2", "FLOAT2"):
            fmt = ">2e" if el.type_name == "FLOAT16_2" else ">2f"
            if el.offset + struct.calcsize(fmt) > stride:
                raise ValueError("Stage texture coordinates exceed vertex stride")
            coords[el.usage_index] = (fmt, el.offset)
    if second_uv is not None and (second_uv not in coords or uv_index not in coords):
        raise ValueError("Missing stage texture coordinates")
    if color_off is not None and color_off + 4 > stride:
        raise ValueError("Stage color exceeds vertex stride")

    def uv(base: int, index: Optional[int]) -> Tuple[float, float]:
        if index not in coords:
            return 0.0, 0.0
        fmt, offset = coords[index]
        return struct.unpack_from(fmt, raw_vb, base + offset)

    if pos_off + 12 > stride or gd.vertex_count * stride > len(raw_vb):
        raise ValueError("Stage vertices exceed stream bounds")
    max_verts = gd.vertex_count
    output_stride = _VERTEX_STRIDE[binding]
    out = bytearray(max_verts * output_stride)

    for v in range(max_verts):
        base = v * stride
        px, py, pz = struct.unpack_from(">3f", raw_vb, base + pos_off)
        if binding == 3:
            color = 0xFFFFFFFF if color_off is None else struct.unpack_from(">I", raw_vb, base + color_off)[0]
            struct.pack_into("<3fI4f", out, v * 32, px, py, pz, color, *uv(base, uv_index), *uv(base, second_uv))
            continue
        nx, ny, nz = 0.0, 1.0, 0.0
        if norm_off is not None and base + norm_off + 4 <= len(raw_vb):
            if norm_type == "FLOAT3" and base + norm_off + 12 <= len(raw_vb):
                nx, ny, nz = struct.unpack_from(">3f", raw_vb, base + norm_off)
            else:
                word = struct.unpack_from(">I", raw_vb, base + norm_off)[0]
                nx, ny, nz = unpack_hendec3n(word)
        if normal_uv is not None:
            nx, ny, nz = *uv(base, normal_uv), 0.0

        struct.pack_into("<8f", out, v * output_stride, px, py, pz, nx, ny, nz, *uv(base, uv_index))
        if binding == 2:
            struct.pack_into("<2f", out, v * output_stride + 32, *uv(base, second_uv))

    return bytes(out)


def _opacity_uv(part: "_Submesh") -> Optional[int]:
    """The UV set of a floor's opacity. It takes the place of the normals, which all point up."""
    return next((extra.uv for extra in part.maps if extra.role == OPACITY), None)


def _two_uv_sets(part: "_Submesh", raw_vb: bytes, raw_ib: bytes, gd: inspector.GeoDeclInfo) -> Tuple[Tuple[int, Optional[int]], "_Submesh"]:
    """The UV sets a draw reads, at most two, and the draw with its maps naming the first (0) or second (1).

    Most highlight masks repeat an earlier set.
    """
    coords = {el.usage_index: (">2e" if el.type_name == "FLOAT16_2" else ">2f", el.offset) for el in gd.elements
              if el.usage_name == "TEXCOORD" and el.type_name in ("FLOAT16_2", "FLOAT2")}
    used = {i for i in struct.unpack_from(f">{part.count}H", raw_ib, part.start * 2) if i < gd.vertex_count}

    def same(a: int, b: int) -> bool:
        (fa, oa), (fb, ob) = coords[a], coords[b]
        return all(abs(p - q) < 2e-3 for v in used for p, q in zip(
            struct.unpack_from(fa, raw_vb, v * gd.vertex_stride + oa), struct.unpack_from(fb, raw_vb, v * gd.vertex_stride + ob)))

    sets, maps = [part.uv], []
    for extra in part.maps:
        place = 0
        if extra.role == OPACITY:
            maps.append(extra)
            continue
        if extra.role != 3 and extra.uv in coords and part.uv in coords:  # a reflection makes its own
            place = next((n for n, known in enumerate(sets) if known == extra.uv or same(known, extra.uv)), len(sets))
        if place == len(sets):
            if place == 2:
                # shortcut: the game's meshes hold two UV sets. A third layer of the few that have one is
                # left out; without its mask a highlight is too.
                if extra.role == MASK:
                    part = part._replace(material=(*part.material[:12], 0.0))
                continue
            sets.append(extra.uv)
        maps.append(extra._replace(uv=place))
    return (sets[0], sets[1] if len(sets) > 1 else None), part._replace(uv=0, maps=tuple(maps[:2]))


def convert_index_buffer(raw_ib: bytes, max_vertex: Optional[int] = None) -> bytes:
    """Convert Xbox 360 BE u16 triangle-strip indices (with 0xFFFF restarts) into D3D8 LE strip."""
    total_u16 = len(raw_ib) // 2
    if total_u16 < 3:
        return b""
    raw_indices = struct.unpack_from(f">{total_u16}H", raw_ib, 0)

    # Split on Xbox 360 0xFFFF primitive restart markers and stitch strips with degenerate tris.
    strips: List[List[int]] = []
    cur: List[int] = []
    for idx in raw_indices:
        if idx == 0xFFFF:
            if len(cur) >= 3:
                strips.append(cur)
            cur = []
            continue
        if max_vertex is not None and idx >= max_vertex:
            # Stop at out-of-range trailing indices (e.g. instanced/unused tail in AQU IB[1]).
            if len(cur) >= 3:
                strips.append(cur)
            cur = []
            break
        cur.append(idx)
    if len(cur) >= 3:
        strips.append(cur)

    return _stitch_strips(strips)


def _stitch_strips(strips: List[List[int]]) -> bytes:
    """Join strips into one LE strip."""
    stitched: List[int] = []
    for strip in strips:
        if stitched:
            # Preserve triangle-strip winding parity with degenerate bridge vertices.
            if len(stitched) % 2 == 1:
                stitched.append(stitched[-1])
            stitched.append(stitched[-1])
            stitched.append(strip[0])
        stitched.extend(strip)
    return struct.pack(f"<{len(stitched)}H", *stitched)


# Clockwise fade-split outlines (kept simple so _fade_effects stays within CUSTOM_OCCLUDER_VERTEX_MAX).
# DOA4 binds no walls or floor at all (0x82546ca8) for AQU, KYR and POL. AQU and POL ship the same unrelated test
# arena; KYR's DAT describes a different stage. No versus or story fight takes place in KYR and POL.
ARENAS = {
    "AQU": ((-4, -4), (-4, 4), (4, 4), (4, -4)),
    "KYR": ((-2, -3.5), (-2, 2.5), (3, 2.5), (3, -3.5)),
    # The stage's front is open: its side lies past the camera's reach, or the auditorium would hide.
    "POL": ((-9.55, -14.0), (-9.55, 7.2), (-8.5, 8.2), (-8.5, 11.0), (8.5, 11.0), (8.5, 8.2), (9.55, 7.2), (9.55, -14.0)),
    "CP": ((-12.65, -23.0), (-12.65, 18.9), (4.0, 18.9), (4.0, -23.0)),  # its walls are doa4_collision's
    "NY": ((-4.2, -4.0), (-4.2, 2.0), (7.2, 2.0), (7.2, -4.0)),
    # Six sides, so that each of the Crash Club's curved rails lies behind one for wall fading.
    "RAY": tuple((-5.6 * math.cos(i * math.pi / 3), 5.6 * math.sin(i * math.pi / 3)) for i in range(6)),
    "TS2": ((-3.1, -6.6), (-6.95, 2.6), (-2.9, 4.7), (2.9, 4.7), (6.95, 2.6), (3.1, -6.6)),
}


# Wall types that stop fighters but let the camera pass (camera_wall_type_passes, 0x33bc0;
# fighter wall classifiers 0x102430, 0x102480, 0x1024a0):
#   PLAIN_STOP_TYPE (0x10): plain barrier, no wall slam (matches DOA4 0x10 / 0x1c / open edges).
#   WALL_TYPE       (0x12): solid wall slam (matches DOA4 0x12 / 0x1a / 0x1f / 0x22).
#   DANGER_WALL_TYPE(0x14): danger wall with extra damage & bounce (matches DOA4 0x25 / 0x27).
PLAIN_STOP_TYPE = 0x10
WALL_TYPE = 0x12
DANGER_WALL_TYPE = 0x14
# How far from the stage's middle a slam on the floor hurts (0x82685258, 0x822a9f98): over the Crash Club's neon grid.
DANGER_FLOORS = {"RAY": 3.6}
# The next type up does the same to a fighter and holds the camera inside too.
CAMERA_WALL = 1

# Per-stage clockwise collision polygons and per-edge DOA2U wall types audited against DOA4's
# S*_DAT.BIN collision chunks (RAY, NY) and stage meshes (AQU, KYR, POL).
COLLISION_WALLS: Dict[str, Tuple[Tuple[Tuple[float, float], int], ...]] = {
    # AQU (Tatami): open wall-less tatami mat (0 vertical wall tris in stage_AQU.tp).
    "AQU": tuple((pt, PLAIN_STOP_TYPE) for pt in ARENAS["AQU"]),
    # KYR (Kyoto Room): solid four-walled room.
    "KYR": tuple((pt, WALL_TYPE) for pt in ARENAS["KYR"]),
    # POL (Opera House): the head of the stairs down to the stalls, the balustrades and a drum on each side, the first
    # step of the grand stairs, and the front edge.
    # shortcut: the whole stage as it is drawn, since DOA4 has no limit here. Replace it if a DOA4 fight there is found.
    "POL": (
        ((-6.0, -5.65), PLAIN_STOP_TYPE),
        ((-9.3, -3.6), WALL_TYPE),
        ((-9.55, 7.2), WALL_TYPE),
        ((-8.5, 8.2), WALL_TYPE),
        ((-8.5, 11.0), PLAIN_STOP_TYPE),
        ((8.5, 11.0), WALL_TYPE),
        ((8.5, 8.2), WALL_TYPE),
        ((9.55, 7.2), WALL_TYPE),
        ((9.3, -3.6), PLAIN_STOP_TYPE),
        ((6.0, -5.65), PLAIN_STOP_TYPE),
    ),
    # NY (Dojo, SNY_DAT.BIN chunk[0]): main room x=-4.2..7.2, z=-4..2, its open north side with the revolving wall
    # (z=-7.9), and the corridor behind it to z=18 with the gallery beside it (x < -1.5). COLLISION_BOXES holds what
    # stands inside.
    "NY": (
        ((-4.2, -4.0), WALL_TYPE),
        ((-4.2, 2.0), WALL_TYPE),
        ((-1.5, 2.0), WALL_TYPE),
        ((-1.5, 5.4), WALL_TYPE),
        ((-4.7, 5.4), WALL_TYPE),
        ((-4.7, 18.0), WALL_TYPE),
        ((4.5, 18.0), WALL_TYPE),
        ((4.5, 2.0), WALL_TYPE),
        ((7.2, 2.0), WALL_TYPE),
        ((7.2, -4.0), WALL_TYPE),
        ((4.5, -4.0), WALL_TYPE),
        ((4.15, -4.43), WALL_TYPE),
        ((3.71, -6.73), WALL_TYPE),
        ((3.5, -7.2), WALL_TYPE),
        ((3.5, -7.9), DANGER_WALL_TYPE),
        ((0.5, -7.9), WALL_TYPE),
        ((0.5, -7.2), WALL_TYPE),
        ((-1.5, -7.2), WALL_TYPE),
        ((-1.5, -4.0), WALL_TYPE),
    ),
    # Its veranda over the garden (chunk[1]). The camera may go out there, but not into the house.
    # shortcut: a fall through the gap in the railing (x=1.4..2.6) leads to NY2, a stage of its own; a wall, until one of
    # the game's 8 custom stage ids is free for it.
    "NY/1": (
        ((-2.0, -14.1), WALL_TYPE),
        ((-2.0, -8.1), WALL_TYPE + CAMERA_WALL),
        ((0.5, -8.1), DANGER_WALL_TYPE + CAMERA_WALL),
        ((3.5, -8.1), WALL_TYPE + CAMERA_WALL),
        ((6.0, -8.1), WALL_TYPE),
        ((6.0, -14.1), WALL_TYPE),
    ),
    # RAY (The Crash Club, SRAY_DAT.BIN chunk[0]): 24-sided circle r=5.70m, all type 0x25 (danger wall).
    "RAY": tuple(((-5.7 * math.cos(i * math.tau / 24), 5.7 * math.sin(i * math.tau / 24)), DANGER_WALL_TYPE)
                 for i in range(24)),
}

# The Dojo's breakable screens (DOA4 0x834c73f0 shoji[0..23]), by the wall they stand in: (axis, ((obj, x, z), ...)).
# Axis x: it stands along x and falls toward +-z. Axis z: along z, toward -+x.
_NY_SCREENS = (
    ("x", ((14, 3.74, 2.13), (16, 3.74, 2.07))),
    ("x", ((18, -0.74, 2.07), (20, -0.74, 2.13))),
    ("x", ((22, 3.74, 5.33), (24, 3.614, 5.27))),
    ("x", ((26, -0.127, 5.27), (28, -0.74, 5.33))),
    ("x", ((30, 3.74, 8.53), (32, 3.033, 8.47))),
    ("x", ((34, -0.557, 8.47), (36, -0.74, 8.53))),
    ("x", ((38, -0.728, 11.67), (40, -0.728, 11.73))),
    ("x", ((42, 3.727, 11.73), (44, 3.727, 11.67))),
    ("z", ((84, -1.57, 7.642), (87, -1.632, 7.642))),
    ("z", ((89, -1.57, 10.842), (92, -1.632, 10.842))),
    ("z", ((94, -1.57, 14.043), (97, -1.632, 14.043))),
    ("x", ((99, -0.743, 14.87),)),
    ("x", ((101, 3.743, 14.87),)),
)
_NY_SCREEN_HALF = 0.75
# Half of the box around a screen. The game pushes a fighter out by the nearest side, and one runs 0.13 m in an update, so one of
# 0.07, which is what DOA4 has, lets a runner out at its back.
_NY_SCREEN_THICK = 0.25


def _screen_box(axis: str, screens) -> Tuple[float, float, float, float, int]:
    xs, zs = [x for _, x, _ in screens], [z for _, _, z in screens]
    along, across = (xs, zs) if axis == "x" else (zs, xs)
    middle = sum(across) / len(across)
    a0, a1, c0, c1 = min(along) - _NY_SCREEN_HALF, max(along) + _NY_SCREEN_HALF, middle - _NY_SCREEN_THICK, middle + _NY_SCREEN_THICK
    return (a0, c0, a1, c1, PLAIN_STOP_TYPE) if axis == "x" else (c0, a0, c1, a1, PLAIN_STOP_TYPE)


# What stands inside an outline: (x0, z0, x1, z1, wall type). The Dojo's screens come first (_ny_scripts counts
# on it), then the gallery's posts. The camera passes them all, or it jams where they stand close to a wall.
COLLISION_BOXES: Dict[str, Tuple[Tuple[float, float, float, float, int], ...]] = {
    "NY": tuple(_screen_box(*stack) for stack in _NY_SCREENS)
    + tuple((-1.7, z, -1.5, z + 0.2, WALL_TYPE) for z in (8.4, 11.6, 14.8)),
}


class _Grid(NamedTuple):
    """A heightmap's quarter-meter grid."""
    width: int = 83
    height: int = 83
    min_x: float = -10.25
    min_z: float = -10.25
    base_y: float = 0.0


COLLISION_GRIDS = {"NY": _Grid(51, 108, -5.0, -8.25, -0.1), "NY/1": _Grid(35, 28, -2.25, -14.5),
                   "POL": _Grid(81, 71, -10.0, -6.25)}
# The areas of a stage with walls from COLLISION_WALLS, by their names there.
STAGE_AREAS = {"NY": ("NY", "NY/1")}


def _floor_height(code: str, x: float, z: float) -> float:
    """The Dojo's gallery and the corridor's end lie a step lower, the ways to its veranda higher."""
    if code == "NY":
        return -0.1 if z > 2 and x < -1.5 or z > 15 else 0.2 if z < -7.2 else 0.1 if z < -4 else 0.0
    return 0.1 if code == "NY/1" and z > -11.3 else 0.0


def collision_outline_and_types(code: str) -> Tuple[Tuple[Tuple[float, float], ...], Tuple[int, ...]]:
    """Return (outline_points, edge_wall_types) for a DOA4 stage's collision.bin."""
    spec = COLLISION_WALLS.get(code)
    if spec is not None:
        camera = CAMERA_WALL if "room" in DOA4_STAGE_META.get(code, {}) else 0
        return tuple(pt for pt, _ in spec), tuple(wt + camera for _, wt in spec)
    outline = ARENAS.get(code, ARENAS["AQU"])
    return outline, (WALL_TYPE,) * len(outline)


def _point_in_polygon(x: float, z: float, edges) -> bool:
    """True if (x, z) is inside or on the boundary of a simple polygon (convex or non-convex)."""
    inside = False
    for (ax, az), (bx, bz) in edges:
        # On-segment boundary check (inclusive, matching the previous convex strict-> test).
        dx, dz = bx - ax, bz - az
        if abs((x - ax) * dz - (z - az) * dx) <= 1e-9:
            if min(ax, bx) - 1e-9 <= x <= max(ax, bx) + 1e-9 and min(az, bz) - 1e-9 <= z <= max(az, bz) + 1e-9:
                return True
        if (az > z) != (bz > z):
            x_cross = ax + (z - az) * (bx - ax) / (bz - az)
            if x < x_cross:
                inside = not inside
    return inside


def _drawn_floor(ground, grid: _Grid) -> Dict[Tuple[int, int], float]:
    """The height of what is drawn at each grid point, for a floor with low steps."""
    box = grid.min_x, 0, grid.min_z, 0
    floor: Dict[Tuple[int, int], float] = {}
    for triangle in ground:
        if all(-0.05 < y < 0.3 for _, y, _ in triangle):
            for at, y in doa4_collision._heights(triangle, box, grid.width, grid.height):
                floor[at] = max(floor.get(at, 0.0), y)
    doa4_collision._spread(floor, grid.width, grid.height)
    return floor


def build_heightmap(code: str, ground=()) -> bytes:
    """Build a stage's collision.bin: the quarter-unit grid used by 0x141720 and the walls. ground is what is drawn and
    lies flat, for a stage whose floor is not level."""
    outline, types = collision_outline_and_types(code)
    grid = COLLISION_GRIDS.get(code, _Grid())
    drawn = _drawn_floor(ground, grid)
    edges = list(zip(outline, outline[1:] + outline[:1]))
    corners, segments = list(outline), [(i, (i + 1) % len(edges), wall) for i, wall in enumerate(types)]
    for x0, z0, x1, z1, wall in COLLISION_BOXES.get(code, ()):  # the other way round: its outside is walkable
        n = len(corners)
        corners += [(x0, z0), (x1, z0), (x1, z1), (x0, z1)]
        segments += [(n + i, n + (i + 1) % 4, wall) for i in range(4)]
    vertices = 0x18 + align_up(grid.width * grid.height * 2, 4)
    walls = vertices + 12 * len(corners)
    end = walls + 8 * len(segments)
    out = bytearray(16 + end)
    struct.pack_into("<4I6I", out, 0, 16, 0, 0, 0, 24, vertices, walls, end, 0, 0)
    for ix in range(grid.width):
        x = grid.min_x + ix * 0.25
        for iz in range(grid.height):
            z = grid.min_z + iz * 0.25
            cell = round((drawn.get((ix, iz), _floor_height(code, x, z)) - grid.base_y) * 1024)
            if not _point_in_polygon(x, z, edges):
                cell = 0xF000 | (cell if drawn else 0)
            # The game tests walls in cells of zone 0xf alone (0x146a60). Such a cell keeps its height.
            if any(x < x1 and x + 0.25 > x0 and z < z1 and z + 0.25 > z0 for x0, z0, x1, z1, _ in COLLISION_BOXES.get(code, ())):
                cell |= 0xF000
            struct.pack_into("<H", out, 40 + 2 * (ix * grid.height + iz), cell)
    for i, (x, z) in enumerate(corners):
        struct.pack_into("<3f", out, 16 + vertices + i * 12, x, 4.0, z)
    for i, (a, b, wall) in enumerate(segments):
        (x, z), (nx, nz) = corners[a], corners[b]
        angle = round(math.atan2(z - nz, nx - x) * 65536 / math.tau) & 0xFFFF
        struct.pack_into("<3HBB", out, 16 + walls + i * 8, a, b, angle, wall, 0)
    return bytes(out)


def build_areas(code: str, ground: Sequence = ()) -> bytes:
    """collision.bin with each of a stage's areas."""
    table, out = [], b""
    for area in STAGE_AREAS.get(code, (code,)):
        table.append(16 + len(out))
        out += build_heightmap(area, ground)[16:]
        out += bytes(-len(out) % 16)
    return struct.pack("<4I", *table, *[0] * (4 - len(table))) + out


class _Map(NamedTuple):
    """A texture over a surface's first one."""
    texture: int
    role: int
    uv: int
    mode: int = 0
    scroll: int = 0
    step: int = 0
    phase: int = 0


class _Submesh(NamedTuple):
    start: int
    count: int
    diffuse: int
    uv: int = 0
    maps: Tuple[_Map, ...] = ()
    material: Tuple[float, ...] = ()
    flags: int = LIT
    blend: bool = False
    cutout: bool = False
    cull: bool = False
    under_floor: bool = False
    floor_blend: bool = False


def _extract_mdlgeo_submeshes(tp_buf: bytes, stage_code: str = "") -> Dict[Tuple[int, int], List[_Submesh]]:
    """Read the material draws grouped by object and local vertex declaration."""
    if len(tp_buf) < 16 or tp_buf[:4] != b"XPR2":
        return {}
    _, _, _, res_cnt = struct.unpack_from(">4sIII", tp_buf, 0)
    mdl_geo: Optional[bytes] = None
    for i in range(res_cnt):
        if 16 + (i + 1) * 16 > len(tp_buf):
            break
        rtype, roff, rsz, _ = struct.unpack_from(">4sIII", tp_buf, 16 + i * 16)
        if rtype == b"USER":
            chunk = tp_buf[12 + roff : 12 + roff + rsz]
            if len(chunk) >= 0x30 and chunk[:7] == b"MdlGeo\x00":
                mdl_geo = chunk
                break
    if mdl_geo is None:
        return {}

    obj_cnt = struct.unpack_from(">I", mdl_geo, 0x14)[0]
    otbl = struct.unpack_from(">I", mdl_geo, 0x20)[0]
    result: Dict[Tuple[int, int], List[_Submesh]] = {}

    for obj_idx in range(obj_cnt):
        if otbl + (obj_idx + 1) * 4 > len(mdl_geo):
            break
        oo = struct.unpack_from(">I", mdl_geo, otbl + obj_idx * 4)[0]
        if oo + 0x30 > len(mdl_geo) or mdl_geo[oo : oo + 7] != b"ObjGeo\x00":
            continue
        sub_cnt = struct.unpack_from(">I", mdl_geo, oo + 0x14)[0]
        stbl = struct.unpack_from(">I", mdl_geo, oo + 0x20)[0]
        for s in range(sub_cnt):
            so_pos = oo + stbl + s * 4
            if so_pos + 4 > len(mdl_geo):
                break
            so = struct.unpack_from(">I", mdl_geo, so_pos)[0]
            abs_s = oo + so
            if abs_s + 0x20 > len(mdl_geo):
                continue
            gd_local = struct.unpack_from(">I", mdl_geo, abs_s + 0x08)[0]
            start_idx = struct.unpack_from(">I", mdl_geo, abs_s + 0x10)[0]
            idx_cnt = struct.unpack_from(">I", mdl_geo, abs_s + 0x14)[0]
            tex_slot_cnt = struct.unpack_from(">I", mdl_geo, abs_s + 0x18)[0]
            tex_tbl_off = struct.unpack_from(">I", mdl_geo, abs_s + 0x1C)[0]
            shader = struct.unpack_from(">I", mdl_geo, abs_s + 0x30)[0] if abs_s + 0x34 <= len(mdl_geo) else 0
            if tex_slot_cnt and abs_s + tex_tbl_off + (tex_slot_cnt - 1) * 0x40 + 0x14 > len(mdl_geo):
                raise ValueError("Stage texture table exceeds model bounds")
            # Texture n is read with UV set n.
            maps = []
            for i in range(tex_slot_cnt):
                texture, mode = struct.unpack_from(">I4xI", mdl_geo, abs_s + tex_tbl_off + i * 0x40 + 8)
                last = i > 0 and i == tex_slot_cnt - 1
                role = LAST_TEXTURE_ROLE.get(shader, LAYER) if last else LAYER
                if texture != 0xFFFFFFFF and role is not None:
                    maps.append(_Map(texture, role, i, mode if role == LAYER else 0))
            # Material 35, a floor over a mirror image, starts with its opacity; the layer after it covers the color.
            opacity = [maps.pop(0)._replace(role=OPACITY)] if shader == 35 and len(maps) > 1 else []
            if maps and (stage_code, maps[0].texture) in MIRROR_PLACEHOLDERS:
                maps.pop(0)
            base = maps.pop(0) if maps else _Map(0xFFFFFFFF, LAYER, 0)
            maps = opacity + maps
            material = ()
            blend = add = cutout = cull = 0
            if tex_tbl_off >= 0xB4 and abs_s + 0xB4 <= len(mdl_geo):
                material = struct.unpack_from(">13f", mdl_geo, abs_s + 0x80)
                if not all(math.isfinite(value) for value in material):
                    raise ValueError("Non-finite stage material")
                if shader not in SPECULAR_SHADERS:
                    material = (*material[:12], 0.0)
                blend, add, cutout, cull = struct.unpack_from(">I4xI4xI12xI", mdl_geo, abs_s + 0x50)
            flags = 0 if shader in VERTEX_COLOR_SHADERS else LIT
            if shader in SPECULAR_IN_LIGHT_SHADERS:
                flags |= SPECULAR_IN_LIGHT
            if blend and add == 1:
                flags |= ADDITIVE
            if abs_s + 0x38 <= len(mdl_geo) and struct.unpack_from(">I", mdl_geo, abs_s + 0x34)[0] == 0:
                flags |= UNFOGGED
            rig = SCENERY_RIG_OBJECTS.get(stage_code, {}).get(obj_idx, 0)
            if rig:
                flags |= (rig & 0xF) << RIG_SHIFT
            scroll_spec = SCROLLS.get(stage_code, {}).get(obj_idx, 0)
            if isinstance(scroll_spec, dict):
                s0_scroll, s1_scroll = scroll_spec.get(s, (0, 0))
            else:
                s0_scroll, s1_scroll = scroll_spec, 0
            if s0_scroll:
                flags |= (s0_scroll & 0xFFFF) << SCROLL_SHIFT
            if s1_scroll:
                maps = [m._replace(scroll=s1_scroll) if m.role == LAYER else m for m in maps]
            result.setdefault((obj_idx, gd_local), []).append(
                _Submesh(start_idx, idx_cnt, base.texture, base.uv, tuple(maps), material, flags,
                         bool(blend), bool(cutout), bool(cull))
            )

    return result


def _bounding_sphere(le_vb: bytes, stride: int, indices_le: bytes, start: int, count: int) -> Tuple[float, ...]:
    """The box center and radius around the vertices one strip draws."""
    points = [struct.unpack_from("<3f", le_vb, i * stride)
              for i in set(struct.unpack_from(f"<{count}H", indices_le, start * 2))]
    center = tuple((min(axis) + max(axis)) / 2 for axis in zip(*points))
    return (*center, max(math.dist(center, point) for point in points))


def _dimmed(le_vb: bytes, le_ib: bytes, parts: Sequence[_Submesh], textures: Dict[int, float]) -> bytes:
    """The colored vertices (binding 3) with those of the parts that have these textures darkened."""
    out = bytearray(le_vb)
    for part in parts:
        amount = textures.get(part.diffuse)
        if amount is not None:
            for vertex in set(struct.unpack_from(f"<{part.count + 2}H", le_ib, part.start * 2)):
                at = vertex * _VERTEX_STRIDE[3] + 12
                out[at : at + 3] = (round(channel * amount) for channel in le_vb[at : at + 3])
    return bytes(out)


def _build_doa2u_obj_block(
    le_vb: bytes,
    indices_le: bytes,
    subblocks: List[_Submesh],
    binding: int,
) -> Tuple[bytearray, int, int]:
    """Build a DOA2U OBJ\\0 block with one or more chained material/draw sub-blocks.

    Subblocks use remapped textures and strip primitive counts.
    Matches stage_WAL.xpr, sub_00289C80, sub_00288AA0, and sub_00287000.
    """
    idx_count = len(indices_le) // 2
    stride = _VERTEX_STRIDE[binding]
    body = bytearray(0xA0)
    body[0:4] = b"OBJ\x00"
    struct.pack_into("<I", body, 0x08, 4)  # 4 pairs = 8 stream descriptors (+0x20..+0x9F)
    struct.pack_into("<I", body, 0x0C, idx_count)
    struct.pack_into("<4f", body, 0x10, 0.0, 0.0, 0.0, 10000.0)
    stream = 0x20 + binding * 0x10
    struct.pack_into("<4I", body, stream, len(le_vb) // stride, 0, idx_count, 0)

    for part in subblocks:
        tex_count = 1 + len(part.maps)
        subblock_size = 0x80 + tex_count * 0x10
        sub = bytearray(subblock_size)
        # Block type 3 goes to the depth-sorted blended list (0x288aa0); 0x100 sorts it by
        # its own sphere (0x2871c0). Render states (0x286c00): 1 culls, 8 keeps depth unwritten.
        # A floor over a mirror image goes to the list before it (1), under the fighters' shadows;
        # mirrored blended parts below y=0 (e.g. POL chandelier crystals/glows) go in list 1 too so
        # they draw before the floor writes depth.
        floor = _opacity_uv(part) is not None or part.floor_blend
        struct.pack_into("<I", sub, 0x00, 0x80000001 if (floor or part.under_floor) else 0x80000103 if part.blend else 0x80000000)
        struct.pack_into("<I", sub, 0x04, subblock_size)
        no_zwrite = part.blend and (part.under_floor or not (part.cutout or floor))
        struct.pack_into("<I", sub, 0x0C, int(part.cull) | (8 if no_zwrite else 0))
        struct.pack_into("<4f", sub, 0x10, *_bounding_sphere(le_vb, stride, indices_le, part.start, part.count + 2))
        mat = part.material or (1, 1, 1, 0, 0.5, 0.5, 0.5, 0, 0, 0, 0, 0, 0)
        struct.pack_into("<4f", sub, 0x20, *mat[4:7], 1.0)
        struct.pack_into("<4f", sub, 0x30, *mat[:3], 1.0)
        struct.pack_into("<4f", sub, 0x40, *mat[8:11], 1.0)
        struct.pack_into("<f", sub, 0x60, mat[12])
        struct.pack_into("<I", sub, 0x64, tex_count)
        struct.pack_into("<I", sub, 0x68, STAGE_MATERIAL_FLAG)
        struct.pack_into("<I", sub, 0x6C, 0xFFFFFFFF)
        # The game binds MODULATE(texture, vertex color), with a -1.5 LOD bias in negative half steps.
        struct.pack_into("<4I", sub, 0x70, part.diffuse, part.flags, 1, 3 << 8)
        for i, extra in enumerate(part.maps):
            if extra.role == LAYER:
                use = extra.role | ((extra.mode + 1) << 4) | (SECOND_UV if extra.uv else 0) | ((extra.scroll & 0xFFFF) << 16)
            elif extra.role in (ANIM0, ANIM1):
                mode_bits = ((extra.mode + 1) << 4) if extra.role == ANIM1 else 0
                use = (extra.role | mode_bits | (SECOND_UV if extra.uv else 0) |
                       ((extra.step & 0xFF) << ANIM_STEP_SHIFT) | ((extra.phase & 0xFF) << ANIM_PHASE_SHIFT))
            else:
                use = extra.role | (SECOND_UV if extra.uv else 0)
            struct.pack_into("<4I", sub, 0x80 + i * 0x10, extra.texture, use, 1, 3 << 8)
        tail_off = 0x70 + tex_count * 0x10
        struct.pack_into("<I", sub, tail_off + 0x0, 0x20 | (binding << 16))
        struct.pack_into("<I", sub, tail_off + 0x4, part.start)
        struct.pack_into("<I", sub, tail_off + 0x8, max(1, part.count))
        struct.pack_into("<I", sub, tail_off + 0xC, 2)
        body.extend(sub)

    body.extend(struct.pack("<II", 0, 0x12345678))
    idx_off = len(body)
    body.extend(indices_le)
    while len(body) % 4 != 0:
        body.append(0)
    return body, stream + 0x0C, idx_off


def _used_vertices(le_vb: bytes, le_ib: bytes, stride: int) -> Tuple[bytes, bytes]:
    """Keep only the vertices the indices name, for a stream split between objects."""
    indices = struct.unpack(f"<{len(le_ib) // 2}H", le_ib)
    used = sorted(set(indices))
    place = {old: new for new, old in enumerate(used)}
    return (b"".join(le_vb[i * stride : (i + 1) * stride] for i in used),
            struct.pack(f"<{len(indices)}H", *(place[i] for i in indices)))


# The custom stage runtime's limits (custom_stage_bundle.h): the game's .xpr slot holds the
# header, and memory above the console's holds the vertices and textures.
MAX_XPR_HEADER_BYTES = 0x600000
MAX_XPR_DATA_BYTES = 0x3000000


IDENTITY = (1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0)


def _placed_objects(tp_buf: bytes) -> Dict[int, Tuple[float, ...]]:
    """Each scenery object's 4x4 matrix (row vectors), by object index.

    A node with a parent or children is a joint of an actor (an animal, a spectator) that
    DOA4's code moves. Without its motion the parts would lie at the middle of the arena.
    The matrices only turn and move, so normals keep their length.
    """
    at = tp_buf.find(b"Hie\0")
    if at < 0:
        return {}
    count, table = (struct.unpack_from(">I", tp_buf, at + n)[0] for n in (0x14, 0x20))
    placed = {}
    for i in range(count):
        node = at + struct.unpack_from(">I", tp_buf, at + table + i * 4)[0]
        index, parent, children = struct.unpack_from(">3h", tp_buf, node + 0x40)
        if parent < 0 and children == 0:
            placed[index] = struct.unpack_from(">16f", tp_buf, node)
    return placed


def _hie_actor_trees(tp_buf: bytes) -> Dict[int, List[Tuple[int, int, Tuple[float, float, float]]]]:
    """Rigid-bone trees in Hie, keyed by root object index: [(obj_id, parent_obj_or_-1, bind_pos)]."""
    at = tp_buf.find(b"Hie\0")
    if at < 0:
        return {}
    count, table = (struct.unpack_from(">I", tp_buf, at + n)[0] for n in (0x14, 0x20))
    nodes = []
    for i in range(count):
        node = at + struct.unpack_from(">I", tp_buf, at + table + i * 4)[0]
        pos = struct.unpack_from(">3f", tp_buf, node + 0x30)
        obj_id, parent, nchild = struct.unpack_from(">Hhh", tp_buf, node + 0x40)
        children = struct.unpack_from(f">{nchild}h", tp_buf, node + 0x46) if nchild > 0 else ()
        nodes.append((obj_id, parent, children, pos))
    trees: Dict[int, List[Tuple[int, int, Tuple[float, float, float]]]] = {}
    for idx, (obj_id, parent, children, _) in enumerate(nodes):
        if parent >= 0 or not children:
            continue
        tree: List[Tuple[int, int, Tuple[float, float, float]]] = []
        stack = [idx]
        while stack:
            cur = stack.pop()
            c_obj, c_par, c_ch, c_pos = nodes[cur]
            p_obj = nodes[c_par][0] if c_par >= 0 else -1
            tree.append((c_obj, p_obj, c_pos))
            stack.extend(c_ch)
        tree.sort(key=lambda item: item[0])
        trees[obj_id] = tree
    return trees


def _dat_entry(dat_buf: bytes, index: int) -> bytes:
    """Return one section from a BE offset-table DOA4 S<CODE>_DAT.BIN archive."""
    if len(dat_buf) < 4:
        return b""
    first = struct.unpack_from(">I", dat_buf, 0)[0]
    count = first // 4
    if index < 0 or index >= count or first > len(dat_buf):
        return b""
    offs = struct.unpack_from(f">{count}I", dat_buf, 0)
    start = offs[index]
    # The table can end early, in zeros.
    end = next((off for off in offs[index + 1 :] if off), len(dat_buf))
    return dat_buf[start:end]


def _mat4_mul(a: Tuple[float, ...], b: Tuple[float, ...]) -> Tuple[float, ...]:
    return tuple(
        a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c] + a[r * 4 + 3] * b[12 + c]
        for r in range(4) for c in range(4)
    )


def _euler_xyz_mat4(rx: float, ry: float, rz: float, tx: float = 0.0, ty: float = 0.0, tz: float = 0.0) -> Tuple[float, ...]:
    """DOA4 bone local transform: Rx(rx) * Ry(ry) * Rz(rz) * T(tx, ty, tz), row vectors (0x825625a0, 0x82301e28..fc8)."""
    cx, sx = math.cos(rx), math.sin(rx)
    cy, sy = math.cos(ry), math.sin(ry)
    cz, sz = math.cos(rz), math.sin(rz)
    mx = (1.0, 0.0, 0.0, 0.0, 0.0, cx, sx, 0.0, 0.0, -sx, cx, 0.0, 0.0, 0.0, 0.0, 1.0)
    my = (cy, 0.0, -sy, 0.0, 0.0, 1.0, 0.0, 0.0, sy, 0.0, cy, 0.0, 0.0, 0.0, 0.0, 1.0)
    mz = (cz, sz, 0.0, 0.0, -sz, cz, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 1.0)
    r = _mat4_mul(_mat4_mul(mx, my), mz)
    return (*r[:12], tx, ty, tz, 1.0)


def _eval_actor_bones(
    tree: List[Tuple[int, int, Tuple[float, float, float]]],
    frame_floats: Sequence[float],
) -> Dict[int, Tuple[float, ...]]:
    """Evaluate world matrices for one animation frame (DOA4 0x825625a0 / 0x82564770)."""
    root_obj = tree[0][0]
    root_pos = (frame_floats[0], frame_floats[1], frame_floats[2])
    by_obj = {obj_id: (par_obj, bind_pos) for obj_id, par_obj, bind_pos in tree}
    mats: Dict[int, Tuple[float, ...]] = {}

    def solve(obj_id: int) -> Tuple[float, ...]:
        if obj_id in mats:
            return mats[obj_id]
        par_obj, bind_pos = by_obj[obj_id]
        b = obj_id - root_obj
        rx, ry, rz = frame_floats[3 + b * 3 : 6 + b * 3]
        if par_obj not in by_obj:
            m = _euler_xyz_mat4(rx, ry, rz, *root_pos)
        else:
            m = _mat4_mul(_euler_xyz_mat4(rx, ry, rz, *bind_pos), solve(par_obj))
        mats[obj_id] = m
        return m

    for obj_id, _, _ in tree:
        solve(obj_id)
    return mats


def _bone_parts(tp_buf: bytes, info: inspector.Xpr2StageInfo, submesh_map, obj_id: int) -> List[Tuple[bytes, _Submesh, Tuple[int, ...]]]:
    """Each draw of an actor's bone: its vertices, material and strip."""
    out: List[Tuple[bytes, _Submesh, Tuple[int, ...]]] = []
    for gi, gd in enumerate(info.obj_geos[obj_id].geodecls):
        parts = [p for p in submesh_map.get((obj_id, gi), []) if p.count >= 3 and p.diffuse != 0xFFFFFFFF]
        if not parts:
            continue
        vb_desc, ib_desc = info.vertex_buffers[gd.vertex_buffer], info.index_buffers[gd.index_buffer]
        raw_vb = tp_buf[info.data_base + vb_desc.data_offset :][: vb_desc.size_bytes]
        raw_ib = tp_buf[info.data_base + ib_desc.data_offset :][: ib_desc.size_bytes]
        for part in parts:
            (first, second), part = _two_uv_sets(part, raw_vb, raw_ib, gd)
            le_vb = convert_vertex_buffer(raw_vb, gd, first, second, 0, None)
            strip = convert_index_buffer(raw_ib[part.start * 2 : (part.start + part.count) * 2], max_vertex=gd.vertex_count)
            if len(strip) < 6:
                continue
            le_vb, strip = _used_vertices(le_vb, strip, _VERTEX_STRIDE[0])
            out.append((le_vb, part, struct.unpack(f"<{len(strip) // 2}H", strip)))
    return out


def _merged(parts: Sequence[Tuple[bytes, _Submesh, Sequence[int]]]) -> Optional[List[object]]:
    """One object of these draws, a part a material."""
    stride = _VERTEX_STRIDE[0]
    by_mat: Dict[Tuple[object, ...], Tuple[_Submesh, List[List[int]]]] = {}
    vert_base = 0
    for local_vb, part, idxs in parts:
        key = (part.diffuse, part.flags, part.blend, part.cutout, part.cull, part.maps, part.material)
        by_mat.setdefault(key, (part, []))[1].append([i + vert_base for i in idxs])
        vert_base += len(local_vb) // stride
    merged_vb = b"".join(vb for vb, _, _ in parts)
    merged_ib = b""
    subblocks: List[_Submesh] = []
    for part, strips in by_mat.values():
        strip = _stitch_strips(strips)
        if len(strip) >= 6:
            subblocks.append(part._replace(start=len(merged_ib) // 2, count=len(strip) // 2 - 2))
            merged_ib += strip
    return [merged_vb, merged_ib, subblocks, _vb_bounds(merged_vb, stride), 0] if subblocks else None


def _place_vertices(le_vb: bytes, stride: int, normals: bool, m: Tuple[float, ...]) -> bytes:
    """Move positions (and turn normals) of a LE vertex buffer by a node's matrix."""
    out = bytearray(le_vb)
    for at in range(0, len(out), stride):
        for n, w in ((0, 1.0), (12, 0.0))[: 1 + normals]:
            x, y, z = struct.unpack_from("<3f", out, at + n)
            struct.pack_into("<3f", out, at + n, *(x * m[a] + y * m[4 + a] + z * m[8 + a] + w * m[12 + a] for a in range(3)))
    return bytes(out)


def _is_loose_prop(strips: List[Tuple[bytes, bytes, int]]) -> bool:
    """Whether an object (its strips: vertices, indices, stride) lies where the fight starts, so DOA4's code must place it elsewhere.

    Breakables, their debris, effect sprites and vehicles are modelled around the origin.
    """
    meshes = [[struct.unpack_from("<3f", vb, i * stride) for i in struct.unpack(f"<{len(ib) // 2}H", ib)]
              for vb, ib, stride in strips]
    (x0, x1), (y0, y1), (z0, z1) = ((min(axis), max(axis)) for axis in zip(*(p for strip in meshes for p in strip)))
    half = max(-x0, x1, -z0, z1)
    if y0 > 1.7 or (x0 > 1 or x1 < -1 or z0 > 1 or z1 < -1):
        return False
    if half < 1.5 and y1 > -1.5 or half < 4.6 and y1 > 0.2 and abs(x0 + x1) < 1 and abs(z0 + z1) < 1:
        return True
    if y1 < 0.2 or half > 10:
        return False
    # Nothing else of a prop's size may have a triangle edge through the fighters' space.
    for strip in meshes:
        for tri in zip(strip, strip[1:], strip[2:]):
            if len(set(tri)) < 3:
                continue
            for i in range(3):
                a, b = tri[i - 1], tri[i]
                for t in (0, 0.125, 0.25, 0.375, 0.5, 0.625, 0.75, 0.875):
                    x, y, z = (p + (q - p) * t for p, q in zip(a, b))
                    if 0.2 < y < 1.7 and x * x + z * z < 1:
                        return True
    return False


def _vb_bounds(le_vb: bytes, stride: int = 32) -> Tuple[float, float, float, float, float, float]:
    """Compute (min_x, max_x, min_y, max_y, min_z, max_z) for a LE vertex buffer."""
    v_count = len(le_vb) // stride
    if v_count == 0:
        return (0.0, 0.0, 0.0, 0.0, 0.0, 0.0)
    min_x = min_y = min_z = float("inf")
    max_x = max_y = max_z = float("-inf")
    for v in range(v_count):
        x, y, z = struct.unpack_from("<3f", le_vb, v * stride)
        if x < min_x:
            min_x = x
        if x > max_x:
            max_x = x
        if y < min_y:
            min_y = y
        if y > max_y:
            max_y = y
        if z < min_z:
            min_z = z
        if z > max_z:
            max_z = z
    return (min_x, max_x, min_y, max_y, min_z, max_z)


def _shift_vb_y(le_vb: bytes, dy: float, stride: int) -> bytes:
    """Return a copy of a LE vertex buffer with all Y coordinates offset by dy."""
    out = bytearray(le_vb)
    v_count = len(out) // stride
    for v in range(v_count):
        y = struct.unpack_from("<f", out, v * stride + 4)[0]
        struct.pack_into("<f", out, v * stride + 4, y + dy)
    return bytes(out)


def _cross_quad_candidate(cand: List[object], dz: float = 0.0) -> List[object]:
    """Center a flat billboard sprite by dz and cross it with a 90-degree Y copy so it reads from all angles."""
    le_vb, le_ib, parts, _, binding = cand
    stride = _VERTEX_STRIDE[binding]
    vb0 = _place_vertices(le_vb, stride, False, (*IDENTITY[:12], 0.0, 0.0, dz, 1.0)) if dz != 0.0 else le_vb
    rot90 = (0.0, 0.0, -1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0)
    vb1 = _place_vertices(vb0, stride, binding != 3, rot90)
    vcount = len(vb0) // stride
    base_idx = struct.unpack(f"<{len(le_ib) // 2}H", le_ib)
    new_vb = vb0 + vb1
    new_ib = b""
    new_parts: List[_Submesh] = []
    for part in parts:
        strip = list(base_idx[part.start : part.start + part.count + 2])
        stitched = _stitch_strips([strip, [n + vcount for n in strip]])
        new_parts.append(part._replace(start=len(new_ib) // 2, count=len(stitched) // 2 - 2, cull=False))
        new_ib += stitched
    return [new_vb, new_ib, new_parts, _vb_bounds(new_vb, stride), binding]


def _synth_dust_texture(rgb: Tuple[int, int, int], size: int = 32) -> Tuple[int, bytes]:
    """Build a Morton-swizzled A8R8G8B8 radial puff texture tinted to DOA4's stage dust RGB."""
    r, g, b = rgb
    linear = bytearray(size * size * 4)
    half = (size - 1) * 0.5
    for y in range(size):
        dy = (y - half) / half
        for x in range(size):
            dx = (x - half) / half
            falloff = max(0.0, 1.0 - (dx * dx + dy * dy))
            alpha = int(round(255.0 * falloff * falloff))
            struct.pack_into("<4B", linear, (y * size + x) * 4, b, g, r, alpha)
    fmt = encode_xbox_d3d8_tex_format(XBOX_D3DFMT_A8R8G8B8, size, size, mip_levels=1)
    return fmt, _morton_swizzle_2d(bytes(linear), size, size, 4)


def _synth_dust_candidate() -> List[object]:
    """Unlit double-sided quad for custom_stage_particles.c billboards (binding 3, 32 B/vert)."""
    vb = b"".join(
        struct.pack("<3fI4f", x, y, 0.0, 0xFFFFFFFF, u, v, u, v)
        for x, y, u, v in ((-0.5, -0.5, 0.0, 1.0), (-0.5, 0.5, 0.0, 0.0), (0.5, -0.5, 1.0, 1.0), (0.5, 0.5, 1.0, 0.0))
    )
    ib = struct.pack("<4H", 0, 1, 2, 3)
    part = _Submesh(0, 2, SYNTH_DUST_TEX, flags=0, blend=True, cutout=False, cull=False)
    return [vb, ib, [part], (-0.5, 0.5, -0.5, 0.5, 0.0, 0.0), 3]


def _batch_tiled_candidate(cand: List[object], offsets: List[Tuple[float, float]]) -> List[List[object]]:
    """Duplicate one static candidate at XZ offsets into <=65535-vertex batched OBJ blocks."""
    le_vb, le_ib, parts, _, binding = cand
    stride = _VERTEX_STRIDE[binding]
    v_per_tile = len(le_vb) // stride
    base_idx = struct.unpack(f"<{len(le_ib) // 2}H", le_ib)
    max_per_batch = max(1, 0xFFFE // max(1, v_per_tile))
    batches: List[List[object]] = []
    for start in range(0, len(offsets), max_per_batch):
        chunk = offsets[start : start + max_per_batch]
        vb_parts: List[bytes] = []
        strips_by_part: List[List[List[int]]] = [[] for _ in parts]
        for tile_i, (dx, dz) in enumerate(chunk):
            vb_parts.append(_place_vertices(le_vb, stride, False, (*IDENTITY[:12], dx, 0.0, dz, 1.0)))
            vbase = tile_i * v_per_tile
            for pi, part in enumerate(parts):
                strips_by_part[pi].append([n + vbase for n in base_idx[part.start : part.start + part.count + 2]])
        new_vb = b"".join(vb_parts)
        new_ib = b""
        new_parts: List[_Submesh] = []
        for part, strips in zip(parts, strips_by_part):
            stitched = _stitch_strips(strips)
            new_parts.append(part._replace(start=len(new_ib) // 2, count=len(stitched) // 2 - 2))
            new_ib += stitched
        batches.append([new_vb, new_ib, new_parts, _vb_bounds(new_vb, stride), binding])
    return batches


def _aqu_mat_grid(candidates: List[List[object]], movers: Dict[int, List[List[object]]]) -> None:
    """DOA4 AQU 0x8256c450: keep obj 1 as 1x1, 2x2 and 4x4 LOD tiles (2,752 verts max) for instancing."""
    if 1 not in movers or 2 not in movers:
        return
    base = movers[1]
    for size, key in ((2, -2), (4, -4)):
        offsets = [(float(ix * 8), float(iz * 8)) for ix in range(size) for iz in range(size)]
        movers[key] = [batch for cand in base for batch in _batch_tiled_candidate(cand, offsets)]


def _floor_dust_manifest(code: str, dust_model: int) -> Dict[str, object]:
    """effects.particles for DOA4's shared fighter floor dust (0x82706050, 0x82ba5ef0/5ff8).

    shortcut: DOA4's particle curves are approximated on DOA3's custom_stage_particles presets;
    the scale factor and tint RGB come directly from DOA4 0x82ba5ef0 and 0x82ba5ff8.
    """
    scale, _ = FLOOR_DUST[code]
    def preset(s0: float, s1: float, s2: float, alpha: float, life: int, vy: float = 0.015) -> Dict[str, object]:
        t0, t1, t2 = max(2, life // 4), max(4, life // 2), max(6, (life * 3) // 4)
        return {
            "times": [t0, t1, t2],
            "velocities": [[0.0, vy, 0.0], [0.0, vy * 0.6, 0.0], [0.0, vy * 0.2, 0.0]],
            "scales": [[s0, s0], [s1, s1], [s1 * 1.15, s1 * 1.15], [s2, s2], [s2 * 1.1, s2 * 1.1]],
            "alpha": alpha, "alpha_mul": 1.0, "t_grow": 0, "t_fade": t1, "life": life,
        }
    return {
        "frame_models": [-1] * 16,
        "cloud_model": dust_model,
        "speck_models": [-1, -1],
        "scale_factor": scale,
        "cloud_sphere_scale": 10.0,
        "presets": [
            preset(0.45, 0.95, 1.35, 0.42, 26),        # 0: slide
            preset(0.70, 1.40, 1.95, 0.50, 32, 0.022), # 1: knockdown
            preset(0.35, 0.70, 1.00, 0.32, 20),        # 2: step
            preset(0.45, 0.90, 1.30, 0.38, 22),        # 3: dash
            preset(0.50, 1.05, 1.45, 0.40, 24, 0.020), # 4: jump
            preset(0.40, 0.80, 1.15, 0.35, 22),        # 5: hand brace / land
            preset(0.75, 1.55, 2.15, 0.52, 34, 0.025), # 6: slam
        ],
    }


def _aqu_placements(movers: Dict[int, List[int]]) -> List[Dict[str, object]]:
    """DOA4 AQU 0x8256c450: 8 m grid across [-128, +128] m, obj 2 inside 50 m and obj 1 (4x4/2x2/1x1) outside."""
    placements = [
        {"model_index": model_index, "pos": [float(dx), 0.0, float(dz)]}
        for model_index in movers.get(2, ())
        for dx in range(-48, 56, 8)
        for dz in range(-48, 56, 8)
        if dx * dx + dz * dz < 2500
    ]
    coords = range(-16, 17)
    outer = {(ix, iz) for ix in coords for iz in coords if (ix * 8) ** 2 + (iz * 8) ** 2 >= 2500}
    for size, key in ((4, -4), (2, -2), (1, 1)):
        models = movers.get(key, ())
        if not models:
            continue
        for ix in coords:
            for iz in coords:
                block = [(ix + ox, iz + oz) for ox in range(size) for oz in range(size)]
                if all(cell in outer for cell in block):
                    for cell in block:
                        outer.remove(cell)
                    for model_index in models:
                        placements.append({"model_index": model_index, "pos": [float(ix * 8), 0.0, float(iz * 8)]})
    return placements


def convert_xpr2_to_doa2u_xpr0(tp_buf: bytes, *, stage_code: str = "", dat_buf: bytes = b"") -> Tuple[bytes, Dict[str, object]]:
    """Convert a DOA4 XPR2 stage_<CODE>.tp into a DOA2U XPR0 stage.xpr binary."""
    info = inspector.parse_xpr2(tp_buf)
    data_base = info.data_base
    submesh_map = _extract_mdlgeo_submeshes(tp_buf, stage_code)
    placed = _placed_objects(tp_buf)

    # 1. Convert geometry: one object per vertex stream and pair of texture coordinates.
    # Collect candidate objects first so we can resolve overlapping flat base planes (e.g. AQU).
    candidates: List[List[object]] = []
    movers: Dict[int, List[List[object]]] = {}  # drawn by the stage's effects, in DOA4's own space
    owners: Dict[int, Tuple[int, object]] = {}  # an object and its bounds, by the id of those, which its candidates keep
    moving = _stage_moving_objects(stage_code)
    wet, ripples = WET_ROADS.get(stage_code, (None, ()))
    sea, under_sea = SEAS.get(stage_code), {}
    proj_spec = PROJECTORS.get(stage_code)
    anim_spec = ANIMATED_TEXTURES.get(stage_code, {})
    rain_objs = RAIN_OBJECTS.get(stage_code, ())
    skipped = SKIP_OBJECTS.get(stage_code, set()) - moving
    for obj_idx, obj in enumerate(info.obj_geos):
        if placed and obj_idx not in placed or obj_idx in skipped:
            continue
        scripted = obj_idx in moving
        # An object with two-channel bump maps only carries the frames of a water effect, or is the sea itself.
        if not (sea and obj_idx == sea.object) and any(0 <= part.diffuse < len(info.textures) and info.textures[part.diffuse].format_code == X360_FMT_8_8
               for (index, _), parts in submesh_map.items() if index == obj_idx for part in parts):
            continue
        own: List[List[object]] = []
        for local_gd_idx, gd in enumerate(obj.geodecls):
            parts = [part for part in submesh_map.get((obj_idx, local_gd_idx), []) if part.count >= 3 and part.diffuse != 0xFFFFFFFF]
            if not parts:
                continue
            if gd.vertex_buffer >= len(info.vertex_buffers) or gd.index_buffer >= len(info.index_buffers):
                raise ValueError("Stage stream names a missing buffer")
            vb_desc, ib_desc = info.vertex_buffers[gd.vertex_buffer], info.index_buffers[gd.index_buffer]
            raw_vb = tp_buf[data_base + vb_desc.data_offset :][: vb_desc.size_bytes]
            raw_ib = tp_buf[data_base + ib_desc.data_offset :][: ib_desc.size_bytes]
            # Draws of one kind of light that agree on their UV sets share a stream.
            groups: List[Tuple[Tuple[int, Optional[int]], int, Optional[int], List[_Submesh]]] = []
            for part in parts:
                if any(tex >= len(info.textures) for tex in (part.diffuse, *(extra.texture for extra in part.maps))):
                    raise ValueError("Invalid stage texture index")
                if sea and sea.mirrored and len(part.maps) > 1 and part.maps[0].texture == sea.reflection:
                    # The wet sand (0x82647128): its shader reads the mirror image and the next texture, not the last.
                    part = part._replace(maps=(part.maps[1]._replace(mode=-1),), flags=part.flags | WET)
                (first, second), part = _two_uv_sets(part, raw_vb, raw_ib, gd)
                if obj_idx == wet:
                    part = part._replace(maps=tuple(_Map(tex, RIPPLE, 0) for tex in ripples), flags=MIRROR | UNFOGGED)
                elif sea and obj_idx == sea.object:
                    part = part._replace(
                        diffuse=sea.reflection, maps=tuple(_Map(tex, RIPPLE, 0) for tex in sea.bumps),
                        material=(sea.opacity, sea.bend, sea.fresnel, 0.0, *sea.light, 0.0, *sea.color, 0.0, sea.power),
                        flags=SEA | UNFOGGED | (MIRROR if sea.mirrored else 0) | sea.waves << SCROLL_SHIFT)
                elif obj_idx in rain_objs:
                    part = part._replace(flags=RAIN | UNFOGGED, cull=False)
                if proj_spec and obj_idx == proj_spec["object"]:
                    textures = proj_spec["textures"]
                    part = part._replace(
                        diffuse=textures[0],
                        maps=tuple(_Map(tex, 0, 0) for tex in textures[1:]),
                        flags=PROJECTOR | ADDITIVE | UNFOGGED,
                        blend=True, cutout=False, cull=True,
                    )
                if obj_idx in DEPTH_WRITERS.get(stage_code, ()):
                    part = part._replace(cutout=True)
                if obj_idx in anim_spec:
                    part = _apply_animated_textures(part, anim_spec[obj_idx])
                    if anim_spec[obj_idx].get(0, ((),))[0] is _FOAM:
                        part = part._replace(flags=part.flags | FOAM)
                kind = (part.flags & LIT, _opacity_uv(part))
                for n, (known, uv, other, members) in enumerate(groups):
                    if known == kind and uv == first and (None in (second, other) or second == other):
                        members.append(part)
                        groups[n] = (known, uv, second if other is None else other, members)
                        break
                else:
                    groups.append((kind, first, second, [part]))

            for (lit, normal_uv), first, second, group in groups:
                binding = 3 if not lit else 0 if second is None else 2
                stride = _VERTEX_STRIDE[binding]
                le_vb = convert_vertex_buffer(raw_vb, gd, first, second, binding, normal_uv)
                if placed.get(obj_idx, IDENTITY) != IDENTITY:
                    le_vb = _place_vertices(le_vb, stride, binding != 3 and normal_uv is None, placed[obj_idx])

                bounds = _vb_bounds(le_vb, stride)
                # Skip flat Z=0 origin overlay/curtain/billboard templates (e.g. POL Obj[0..9], Obj[15]).
                if (
                    not scripted
                    and len(info.obj_geos) > 1
                    and gd.vertex_count <= 64
                    and abs(bounds[4]) < 0.01
                    and abs(bounds[5]) < 0.01
                ):
                    continue

                subblocks: List[_Submesh] = []
                le_ib = b""
                for part in group:
                    strip = convert_index_buffer(
                        raw_ib[part.start * 2 : (part.start + part.count) * 2], max_vertex=gd.vertex_count
                    )
                    if len(strip) >= 6:
                        subblocks.append(part._replace(start=len(le_ib) // 2, count=len(strip) // 2 - 2))
                        le_ib += strip
                if not subblocks:
                    continue
                if len(groups) > 1:
                    le_vb, le_ib = _used_vertices(le_vb, le_ib, stride)
                own.append([le_vb, le_ib, subblocks, bounds, binding])
        owners.update({id(cand[3]): (obj_idx, cand[3]) for cand in own})
        if scripted:
            shift_y = _TS2_PIVOT_SHIFT_Y.get(obj_idx, 0.0) if stage_code == "TS2" else 0.0
            if shift_y != 0.0:
                for cand in own:
                    stride = _VERTEX_STRIDE[cand[4]]
                    cand[0] = _shift_vb_y(cand[0], shift_y, stride)
                    cand[3] = _vb_bounds(cand[0], stride)
            if stage_code == "NY":
                if obj_idx in _NY_SHOJI_PIVOT:
                    px, py, pz = _NY_SHOJI_PIVOT[obj_idx]
                    for cand in own:
                        stride = _VERTEX_STRIDE[cand[4]]
                        cand[0] = _place_vertices(cand[0], stride, False, (*IDENTITY[:12], -px, -py, -pz, 1.0))
                        cand[3] = _vb_bounds(cand[0], stride)
                elif obj_idx == 192:
                    own = [_cross_quad_candidate(cand, -0.321) for cand in own]
                elif obj_idx == 190:
                    crossed = [_cross_quad_candidate(cand, 0.0) for cand in own]
                    for fi, tex_id in enumerate(_NY_FLAME_TEXS):
                        movers[-100 - fi] = [
                            [c[0], c[1], [p._replace(diffuse=tex_id) if pi == 0 else p for pi, p in enumerate(c[2])], c[3], c[4]]
                            for c in crossed
                        ]
                    continue
            if stage_code == "RAY" and obj_idx == _RAY_LIGHTNING:
                for i, tex_id in enumerate(_RAY_LIGHTNING_TEXS):
                    movers[-200 - i] = [[c[0], c[1], [p._replace(diffuse=tex_id) for p in c[2]], c[3], c[4]] for c in own]
                continue
            movers[obj_idx] = own
        elif own and (obj_idx in IN_PLACE.get(stage_code, ()) or not _is_loose_prop([(vb, ib[part.start * 2 : (part.start + part.count + 2) * 2], _VERTEX_STRIDE[binding])
                                       for vb, ib, parts, _, binding in own for part in parts])):
            if stage_code == "NY" and obj_idx in (287, 288):
                # Wooden floor over planar mirror: opaque mirror sheet 5 mm below, wood planks blended in list 1.
                for cand in own:
                    stride = _VERTEX_STRIDE[cand[4]]
                    sheet_vb = _shift_vb_y(cand[0], -0.005, stride)
                    sheet_parts = [p._replace(maps=(), flags=MIRROR | UNFOGGED, blend=False, floor_blend=False) for p in cand[2]]
                    candidates.append([sheet_vb, cand[1], sheet_parts, _vb_bounds(sheet_vb, stride), cand[4]])
                    cand[2] = [p._replace(blend=True, floor_blend=True) for p in cand[2]]
            if stage_code == "RAY" and obj_idx == 171:
                # The dance floor's dots lie under its neon grid (obj 192), which the depth sort does not know.
                for cand in own:
                    cand[2] = [p._replace(under_floor=True) for p in cand[2]]
            if sea and obj_idx in sea.under:
                under_sea[obj_idx] = [[vb, ib, [p._replace(under_floor=True) for p in parts], *rest] for vb, ib, parts, *rest in own]
                continue
            if stage_code == "MK" and obj_idx == _FAR_BEACH:
                movers[_FAR_LEAVES], own = ([
                    [*_used_vertices(vb, ib, _VERTEX_STRIDE[binding]), parts, bounds, binding]
                    for vb, all_ib, all_parts, bounds, binding in own
                    for ib, parts in [_only_parts(all_ib, [p for p in all_parts if (p.diffuse == _LEAVES) == leaves])] if parts
                ] for leaves in (True, False))
            candidates.extend(own)
            if stage_code == "TS2" and obj_idx == 125:
                movers[obj_idx] = [list(cand) for cand in own]

    if sea:
        candidates.extend(cand for obj in sea.under for cand in under_sea.get(obj, ()))

    def together(placed):
        return _join([_placed_copy(cand, matrix) for obj, matrix in placed for cand in movers.get(obj, ())])

    for i, group in enumerate(FADE_GROUPS.get(stage_code, ())):
        pivot = _sway_pivot(group)
        movers[_FADE_GROUP_MODELS - i] = _join(
            [cand for obj in group.objects for cand in movers.get(obj, ())]
            + [_placed_copy(cand, (*matrix[:12], *(a - b for a, b in zip(matrix[12:15], pivot)), 1.0))
               for obj, matrix in group.placed for cand in movers.get(obj, ())])
    for i, flags in enumerate(FLAGS.get(stage_code, ())):
        movers[_FLAG_MODELS - i] = _flag_models(flags, movers[flags.objects[0]][0])
    lying: Dict[int, Tuple[float, ...]] = {}
    for i, item in enumerate(BREAKABLES.get(stage_code, ())):
        turned = _euler_xyz_mat4(*item.place[3:])
        for broken, objects in enumerate((item.whole, item.broken)):
            movers[_BREAKABLE_MODELS - 2 * i - broken] = together(_breakable_parts(item, objects, turned))
        for obj in {shard.obj for shard in _breakable_shards(item)}:
            whole = movers[obj][0]
            lying[obj] = _upright(_lying_matrix(whole))
            movers[_SHARD_MODELS - obj] = [_placed_copy(whole, _lying_matrix(whole))]
    if stage_code in GULLS:
        for i, frame in enumerate(_GULL_FRAMES):
            gull = together([(GULLS[stage_code][0] + frame, IDENTITY)])
            # Blended, they do not show before the sky and the sea.
            for cand in gull:
                cand[2] = [p._replace(blend=False) for p in cand[2]]
            movers[_GULL_MODELS - i] = gull
    if stage_code in SPLASHES:
        ring, ring_texs, drop, drop_texs, _ = SPLASHES[stage_code]
        # The ripples' haze would show as dark squares if it were not added.
        for i, tex in enumerate(ring_texs):
            movers[_RING_MODELS - i] = [_sprite(movers[ring][0], tex, ADDITIVE | UNFOGGED, False)]
        for i, tex in enumerate(drop_texs):  # only the foam is added (0x826fe308)
            movers[_DROP_MODELS - i] = [_sprite(movers[drop][0], tex, UNFOGGED | (ADDITIVE if i == 0 else 0), True)]
    for obj in _loose_objects(stage_code):
        movers[_LOOSE_MODELS - obj] = together([(obj, IDENTITY)])
    for obj in _ingredients(stage_code):
        movers.pop(obj, None)
    if stage_code in ACTORS or stage_code in SPECTATORS and dat_buf:
        trees = _hie_actor_trees(tp_buf)
        for root in (*ACTORS[stage_code].roots, *ACTORS[stage_code].chickens[:1]) if stage_code in ACTORS else _spectator_roots(stage_code):
            for obj, _, _ in trees[root]:
                movers[_ACTOR_MODELS - obj] = [_merged(_bone_parts(tp_buf, info, submesh_map, obj))]

    # Offset flat Y=0 base planes slightly downward when a detailed 3D relief floor
    # overlaps the same XZ bounds (prevents Z-fighting on stages like DOA4 AQU).
    for cand in candidates:
        vb_bytes = bytes(cand[0])
        b = cand[3]
        stride = _VERTEX_STRIDE[cand[4]]
        vc = len(vb_bytes) // stride
        if vc < 1000 and abs(b[2]) < 0.005 and abs(b[3]) < 0.005:
            overlaps_relief = False
            for other in candidates:
                if other is cand:
                    continue
                ob = other[3]
                ovc = len(other[0]) // _VERTEX_STRIDE[other[4]]
                if (
                    ovc >= 1000
                    and ob[2] < -0.01
                    and ob[3] > 0.005
                    and ob[0] <= b[1]
                    and ob[1] >= b[0]
                    and ob[4] <= b[5]
                    and ob[5] >= b[4]
                ):
                    overlaps_relief = True
                    break
            if overlaps_relief:
                cand[0] = _shift_vb_y(vb_bytes, -0.05, stride)
                cand[3] = (b[0], b[1], b[2] - 0.05, b[3] - 0.05, b[4], b[5])

    if stage_code == "AQU":
        _aqu_mat_grid(candidates, movers)

    if stage_code == "POL":
        # shortcut: the upper gallery is open above its cornice. Mirror the
        # existing fresco across the opening until a separate roof mesh is found.
        ceiling = b"".join(
            struct.pack("<8f", x, 16.45, z, 0, -1, 0, u, v)
            for z, v in ((-53, 1), (-32, 0), (-11, 1))
            for x, u in ((-20, 0), (20, 1))
        )
        candidates.append([ceiling, struct.pack("<6H", *range(6)), [_Submesh(0, 4, 54)], _vb_bounds(ceiling), 0])

    if any(_opacity_uv(part) is not None for cand in candidates for part in cand[2]):
        candidates = _split_under_floor(candidates)

    ox, oy, oz = DOA4_STAGE_META.get(stage_code, {}).get("origin", (0, 0, 0))
    if (ox, oy, oz) != (0, 0, 0):
        for cand in candidates:
            cand[0] = _place_vertices(cand[0], _VERTEX_STRIDE[cand[4]], False, (*IDENTITY[:12], -ox, -oy, -oz, 1.0))

    if DOA4_STAGE_META.get(stage_code, {}).get("fade_walls"):
        candidates = _split_walls(candidates, ARENAS[stage_code])

    if stage_code == "NY":
        for obj in sea.mirrored:
            movers[_NY_REFLECTED - obj] = [list(cand) for cand in candidates if owners.get(id(cand[3]), (None,))[0] == obj]
        # What hides together is one model, or there would be too many pieces. An area that leaves out some of it keeps those apart.
        for objects in _NY_FADES.values():
            for part in (objects & _NY_OUTSIDE, objects - _NY_OUTSIDE):
                own = [cand for cand in candidates if owners.get(id(cand[3]), (None,))[0] in part]
                if len(own) > 1:
                    joined = _join(own)
                    owners.update({id(cand[3]): (min(part), cand[3]) for cand in joined})
                    candidates = [cand for cand in candidates if not any(cand is other for other in own)] + joined
    model_objects = [owners.get(id(cand[3]), (None,))[0] for cand in candidates]
    mover_models = {}
    for obj_idx, own in movers.items():
        model_objects += [obj_idx] * len(own)
        mover_models[obj_idx] = list(range(len(candidates), len(candidates) + len(own)))
        candidates.extend(own)

    dust_model: Optional[int] = None
    if stage_code in FLOOR_DUST:
        dust_model = len(candidates)
        candidates.append(_synth_dust_candidate())
    # 2. Only textures bound by retained draws consume slot space.
    used = sorted({tex for _, _, parts, _, _ in candidates for part in parts
                   for tex in (part.diffuse, *(extra.texture for extra in part.maps)) if tex >= 0})
    tex_index = {tex: i for i, tex in enumerate(used)}
    synth_texs: List[Tuple[int, bytes]] = []
    if dust_model is not None:
        tex_index[SYNTH_DUST_TEX] = len(used) + len(synth_texs)
        synth_texs.append(_synth_dust_texture(FLOOR_DUST[stage_code][1]))
    converted_vbs: List[bytes] = []
    obj_blocks: List[Tuple[bytearray, int, int]] = []
    total_verts = 0
    total_indices = 0
    total_subblocks = 0
    for cand in candidates:
        le_vb = bytes(cand[0])
        le_ib = bytes(cand[1])
        if cand[4] == 3:
            le_vb = _dimmed(le_vb, le_ib, cand[2], DIMMED.get(stage_code, {}))
        subblocks = [part._replace(diffuse=tex_index[part.diffuse],
                                   maps=tuple(extra._replace(texture=tex_index[extra.texture]) for extra in part.maps))
                     for part in cand[2]]
        total_verts += len(le_vb) // _VERTEX_STRIDE[cand[4]]
        total_indices += len(le_ib) // 2
        total_subblocks += len(subblocks)
        obj_blocks.append(
            _build_doa2u_obj_block(
                le_vb=le_vb,
                indices_le=le_ib,
                subblocks=subblocks,
                binding=cand[4],
            )
        )
        converted_vbs.append(le_vb)

    # 3. Assemble MDL\0 inside XPR0 UserData (starts at file offset 0x14).
    obj_cnt = len(obj_blocks)
    tex_cnt = len(used) + len(synth_texs)
    mdl_header_size = 20 + obj_cnt * 4
    mdl_buf = bytearray(mdl_header_size)
    struct.pack_into("<4sIIII", mdl_buf, 0, b"MDL\x00", obj_cnt, tex_cnt, 0, obj_cnt)

    # File-relative offsets to each OBJ\0 block (UserData header ends at 0x14).
    cur_file_off = 0x14 + mdl_header_size
    for i, (ob, patch_off, idx_off) in enumerate(obj_blocks):
        struct.pack_into("<I", mdl_buf, 20 + i * 4, cur_file_off)
        struct.pack_into("<I", ob, patch_off, cur_file_off + idx_off)
        mdl_buf.extend(ob)
        cur_file_off += len(ob)

    while len(mdl_buf) % 4 != 0:
        mdl_buf.append(0)

    converted_texs: List[Tuple[int, bytes]] = []
    for i in used:
        if i >= len(info.textures):
            raise ValueError("Missing stage texture")
        tex = info.textures[i]
        xfmt, block, bpb = X360_TO_XBOX_D3DFMT[tex.format_code]
        tw, th = tex.width, tex.height
        chain = [(tw, th, tex.data_offset)]
        # Xbox 360 levels are padded to macro tiles. Stop before the packed mip tail.
        offset = tex.mip_offset
        while tex.tiled and offset and len(chain) < tex.mip_levels and min(tw, th) >= 64:
            tw, th = tw // 2, th // 2
            chain.append((tw, th, offset))
            offset += align_up(tw // block, 32) * align_up(th // block, 32) * bpb
        mips = []
        for tw, th, offset in chain:
            bw, bh = max(1, tw // block), max(1, th // block)
            blocks = align_up(bw, 32) * align_up(bh, 32) if tex.tiled else bw * bh
            start = data_base + offset
            raw = tp_buf[start : start + blocks * bpb]
            if len(raw) < bw * bh * bpb:
                raise ValueError("Stage texture exceeds the data section")
            linear = untile_x360_2d(raw, tw, th, block, bpb) if tex.tiled else raw
            tdata = swap_x360_endian(linear, tex.endian)
            if block == 1:
                tdata = _morton_swizzle_2d(tdata, tw, th, bpb)
            if not mips:
                fmt = encode_xbox_d3d8_tex_format(xfmt, tw, th, mip_levels=len(chain))
            mips.append(tdata)
        converted_texs.append((fmt, b"".join(mips)))
    converted_texs.extend(synth_texs)

    # 4. Build data section (128-byte aligned blobs) and XPR0 D3D8 resource descriptors.
    data_section = bytearray()
    res_section = bytearray()

    for vb in converted_vbs:
        off = align_up(len(data_section), 128)
        if off > len(data_section):
            data_section.extend(b"\x00" * (off - len(data_section)))
        res_section.extend(struct.pack("<3I", 0x00800001, off, 0))
        data_section.extend(vb)

    for fmt_dword, tex_bytes in converted_texs:
        off = align_up(len(data_section), 128)
        if off > len(data_section):
            data_section.extend(b"\x00" * (off - len(data_section)))
        res_section.extend(struct.pack("<5I", 0x00040001, off, 0, fmt_dword, 0))
        data_section.extend(tex_bytes)

    res_section.extend(struct.pack("<I", 0xFFFFFFFF))

    # 5. Assemble final XPR0 file (header padded to 2048 bytes, total padded to 2048 bytes).
    header_unpadded_len = 12 + 8 + len(mdl_buf) + len(res_section)
    header_size = align_up(header_unpadded_len, 0x800)
    total_size = align_up(header_size + len(data_section), 0x800)

    if header_size > MAX_XPR_HEADER_BYTES or total_size - header_size > MAX_XPR_DATA_BYTES:
        raise ValueError(f"Stage too big: {header_size:,} B header, {total_size - header_size:,} B data")
    out = bytearray(total_size)
    struct.pack_into("<4sII", out, 0, b"XPR0", total_size, header_size)
    struct.pack_into("<II", out, 12, 0x80000000, len(mdl_buf))
    out[20 : 20 + len(mdl_buf)] = mdl_buf
    res_start = 20 + len(mdl_buf)
    out[res_start : res_start + len(res_section)] = res_section
    out[header_size : header_size + len(data_section)] = data_section

    stats = {
        "objects": obj_cnt,
        "subblocks": total_subblocks,
        "vertex_buffers": len(converted_vbs),
        "textures": tex_cnt,
        "total_vertices": total_verts,
        "total_indices": total_indices,
        "xpr0_header_size": header_size,
        "xpr0_total_size": total_size,
        "shapes": [{struct.unpack_from("<3f", cand[0], i * _VERTEX_STRIDE[cand[4]])
                    for i in set(struct.unpack(f"<{len(cand[1]) // 2}H", cand[1]))} for cand in candidates],
        "ground": _ground(candidates, mover_models) if stage_code == "POL" or any(
            level.downhill for level in doa4_collision.AREAS.get(stage_code, ())) else (),
        "movers": mover_models,
        "dust_model": dust_model,
        "lying": lying,
        "model_objects": model_objects,
        "actors": _actors(stage_code, mover_models, trees, dat_buf) if stage_code in ACTORS else
            _spectators(stage_code, mover_models, trees, dat_buf) if stage_code in SPECTATORS and dat_buf else None,
    }
    return bytes(out), stats


def _ground(candidates, movers: Dict[int, List[int]]) -> List[Tuple[Tuple[float, float, float], ...]]:
    """The triangles drawn in place that one can lie on."""
    moving = {model for models in movers.values() for model in models}
    found = []
    for index, (vb, ib, parts, _, binding) in enumerate(candidates):
        if index in moving:
            continue
        points = [struct.unpack_from("<3f", vb, at) for at in range(0, len(vb), _VERTEX_STRIDE[binding])]
        indices = struct.unpack(f"<{len(ib) // 2}H", ib)
        for part in parts:
            for i in range(part.start, part.start + part.count):
                a, b, c = (points[n] for n in indices[i : i + 3])
                u, v = [q - p for p, q in zip(a, b)], [q - p for p, q in zip(a, c)]
                normal = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
                if abs(normal[1]) > 0.7 * math.hypot(*normal):
                    found.append((a, b, c))
    return found


def _sun(pitch: int, yaw: int, color: Tuple[float, float, float]) -> Dict[str, object]:
    return {"type": "directional", "pitch": pitch, "yaw": yaw, "diffuse": color}


def _lamp(position: Tuple[float, float, float], color: Tuple[float, float, float],
          attenuation: Tuple[float, float, float], reach: float) -> Dict[str, object]:
    """A point light; attenuation is constant, linear and quadratic."""
    return {"type": "point", "position": position, "diffuse": color, "attenuation": attenuation, "range": reach}


def _fighter_lights(lights) -> List[Dict[str, object]]:
    # A DOA4 material takes half of a light (its diffuse color is 0.5); DOA2U's take all of it.
    return [{**light, "diffuse": [round(c / 2, 4) for c in light["diffuse"]]} for light in lights]


def _lighting(sky, ground, scenery, fog, ambient, fighters, glow=None, light_sway=None) -> Dict[str, object]:
    """A stage's light as DOA4 sets it: one set for the scenery, one for the fighters.

    fog is far distance and color, middle distance and color, near distance, and the amount at the middle.
    glow is the brightness from which a pixel spills light, how much of it, and the blur's radius.
    """
    far, far_color, middle, middle_color, near, amount = fog
    scenery_cfg: Dict[str, object] = {"sky": sky, "ground": ground, "lights": scenery, "fog": {
        "far": far, "far_color": [round(c / 255, 4) for c in far_color],
        "middle": middle, "middle_color": [round(c / 255, 4) for c in middle_color], "near": near, "amount": amount}}
    if light_sway:
        scenery_cfg["light_sway"] = light_sway
    # The fighters stand in the same haze. DOA2U has one straight ramp, so take DOA4's slope, and its color 5 m away.
    haze = min(1.0, max(0.0, (5.0 - near) / (middle - near))) if amount else 0.0
    lighting = {
        "ambient": ambient, "lights": _fighter_lights(fighters),
        "fog": {"mode": 3, "color": [round(c / 255 * haze, 4) for c in middle_color],
                "near": near, "far": round(near + (middle - near) / amount, 3)} if amount else {"mode": 0},
        "scenery": scenery_cfg,
    }
    if glow:
        threshold, gain, radius = glow
        lighting["glow"] = {"threshold": threshold, "gain": gain, "radius": radius}
    return lighting


def _apply_animated_textures(part: _Submesh, spec: Dict[int, Tuple[Tuple[int, ...], int, int]]) -> _Submesh:
    """Attach DOA4 animated texture-swap sequences (ANIM0 for slot 0, ANIM1 for slot 1) after UV selection."""
    diffuse = part.diffuse
    extra_maps: List[_Map] = []
    if 0 in spec:
        frames, step, phase = spec[0]
        diffuse = frames[0]
        extra_maps.extend(_Map(tex, ANIM0, 0, step=step, phase=phase) for tex in frames)
    replaced_layer = False
    for m in part.maps:
        if 1 in spec and m.role == LAYER and not replaced_layer:
            frames, step, phase = spec[1]
            extra_maps.extend(_Map(tex, ANIM1, m.uv, m.mode, step=step, phase=phase) for tex in frames)
            replaced_layer = True
        else:
            extra_maps.append(m)
    if 1 in spec and not replaced_layer:
        frames, step, phase = spec[1]
        extra_maps.extend(_Map(tex, ANIM1, 0, 1, step=step, phase=phase) for tex in frames)
    return part._replace(diffuse=diffuse, maps=tuple(extra_maps))


def _ray_lighting() -> Dict[str, object]:
    """RAY (The Crash Club): DOA4's 3-mood cycle (0x82685bf8 / 0x82685938 over 0x82bb6a28,
    0x82bb6b10, 0x82bb6bf8), opposing rotating sirens (-0x100 pitch, +0x100 yaw per update), pulsing
    ambient rig (0x82bb7bd0 / 0x82687680), and orbiting purple fighter light (0x82685720 / 0x82bb718c).
    """
    lamp = lambda col: _lamp((0.2678, -8.0, 0.5369), col, (1.0, 0.05, 0.001), 100.0)
    siren0 = lambda col: _sun(0xF400, 0x9000, col)
    siren1 = lambda col: _sun(0x7400, 0x9000, col)
    mood_a = {"sky": (0.19, 0.16, 0.01), "ground": (0.03, 0.05, 0.07),
              "lights": [lamp((0.16, 0.21, 0.37)), siren0((0.27, 0.48, 0.53)), siren1((0.65, 0.41, 0.04))]}
    mood_b = {"sky": (0.1, 0.3, 0.4), "ground": (0.1, 0.3, 0.4),
              "lights": [lamp((0.16, 0.19, 0.38)), siren0((0.88, 0.18, 0.21)), siren1((0.1, 0.13, 0.05))]}
    mood_c = {"sky": (0.41, 0.33, 0.25), "ground": (0.06, 0.09, 0.24),
              "lights": [lamp((0.38, 0.19, 0.16)), siren0((0.21, 0.88, 0.18)), siren1((0.13, 0.05, 0.1))]}
    base = _lighting(
        mood_a["sky"], mood_a["ground"],
        [lamp((0.16, 0.21, 0.37)),
         {**siren0((0.27, 0.48, 0.53)), "spin": [-256, 256]},
         {**siren1((0.65, 0.41, 0.04)), "spin": [-256, 256]}],
        (11395.0, (249, 255, 255), 20.8, (101, 116, 132), 4.7, 0.46),
        (0.42, 0.42, 0.37),
        [_sun(0, 0xA200, (0.77, 0.71, 0.55)), _sun(0x0400, 0xF400, (0.55, 0.6, 0.85)),
         _sun(0xFC00, 0x4800, (0.55, 0.66, 0.45)),
         {**_lamp((0.0, 3.0, 5.0), (0.5, 0.3, 0.8), (1.0, 0.05, 0.001), 10.0),
          "orbit": {"center": (0.0, 3.0, 0.0), "radius": 5.0, "period": 240}}],
        ((0.85, 0.85, 0.85), (1.0, 1.0, 1.0), 3.0),
    )
    scenery = base["scenery"]
    assert isinstance(scenery, dict)
    scenery["keyframes"] = [
        {"hold": 420, "blend": 120, **mood_a},
        {"hold": 720, "blend": 120, **mood_b},
        {"hold": 420, "blend": 120, **mood_a},
        {"hold": 720, "blend": 120, **mood_c},
    ]
    # Its strength in the 45 updates after a slam on the danger floor (0x82bb7d28): it flickers, then comes back.
    pulse = (0, 0.7, 0, 0.35, *[0.1] * 5, 0.3, *[0.1] * 3, 0.4, 0, 0.3, 0.1, 0.4, 0.1, 0, 0.05, 0.05, 0.1, 0.1,
             0.15, 0.15, 0.2, 0.2, 0.25, 0.25, *(round(0.3 + 0.05 * i, 2) for i in range(15)))
    scenery["rigs"] = [{"base": (0.5, 1.0, 4.0), "amp": (0.5, 1.2, 0.5), "period": 240, "swap_ground_rb": True,
                        "pulse": pulse}]
    return base


# Measured in DOA4's light and fog tables (docs/stages.md, section 4.1).
DOA4_LIGHTING: Dict[str, Dict[str, object]] = {
    # A black void: each round DOA4 puts the lamp over the middle of the fight (0x8256c160).
    "AQU": _lighting(
        (0.22, 0.25, 0.25), (0.0, 0.0, 0.0), [_lamp((0.0, 5.2, 0.0), (0.85, 0.85, 0.83), (0.03, 0.005, 0.0119), 46.5)],
        (50.0, (0, 0, 0), 30.0, (0, 0, 0), 10.0, 1.0),
        (0.41, 0.41, 0.41), [_sun(0, 0x1800, (1.09, 1.06, 0.95)), _sun(0x0400, 0x9A00, (0.35, 0.4, 0.5)),
                             _sun(0x0200, 0xDA00, (0.58, 0.58, 0.49)), _sun(0x0400, 0x5C00, (0.55, 0.55, 0.48))]),
    "NY": _lighting(
        (0.4, 0.35, 0.3), (0.5, 0.45, 0.4), [_sun(0x0A00, yaw, (1.0, 1.0, 1.0)) for yaw in (0x8000, 0xC000, 0, 0x4000)],
        (12000.0, (255, 255, 255), 200.0, (110, 136, 204), 0.0, 0.5),
        (0.42, 0.42, 0.41), [_sun(0, 0xF400, (0.85, 0.75, 0.6)), _sun(0x0400, 0x7400, (0.52, 0.55, 0.58)),
                             _sun(0x0600, 0x3400, (0.48, 0.43, 0.38)), _sun(0x0400, 0xB400, (0.45, 0.45, 0.4))],
        # DOA4 0x82654f58 / 0x82bbde90: 4 directional lights oscillating +/-1024 yaw over 180 updates.
        light_sway=[{"period": 180, "yaw": 1024.0, "pitch": 0.0}] * 4),
    "CP": _lighting(
        (0.15, 0.15, 0.16), (0.35, 0.37, 0.44),
        [_sun(0x5400, 0x5400, (1.1, 1.0, 0.9)), _sun(0x5000, 0xFE00, (1.0, 1.0, 1.1)), _sun(0xE000, 0xFC00, (0.35, 0.35, 0.35))],
        (908.0, (0, 0, 0), 50.0, (145, 175, 165), 0.0, 0.15),
        (0.41, 0.41, 0.41), [_sun(0, 0x4000, (0.98, 0.83, 0.65)), _sun(0x0400, 0xE000, (0.59, 0.7, 0.93)),
                             _sun(0x0600, 0x9E00, (0.6, 0.56, 0.45))],
        ((0.85, 0.85, 0.85), (1.0, 1.0, 1.0), 5.2)),
    "POL": _lighting(
        (0.15, 0.15, 0.15), (0.3, 0.3, 0.3),
        [_lamp((6.18, 5.13, 0.78), (1.0, 1.0, 1.0), (0.6, 0.02, 0.0204), 100.0),
         _lamp((-6.05, 3.75, -0.02), (0.7, 0.7, 0.7), (0.73, -0.03, 0.01), 100.0), _sun(0xFA00, 0x9600, (0.25, 0.25, 0.25))],
        (71.0, (145, 75, 0), 15.0, (145, 75, 0), -100.0, 0.35),
        (0.38, 0.385, 0.42), [_sun(0x1E00, 0x3400, (1.0, 1.0, 1.0)), _sun(0x1E00, 0x7C00, (0.5, 0.5, 0.5)),
                              _sun(0xDE00, 0x9600, (0.25, 0.25, 0.25))],
        ((0.6, 0.55, 0.55), (0.7, 1.1, 1.1), 5.6)),
    "TS2": _lighting(
        (0.43, 0.42, 0.41), (0.36, 0.45, 0.45),
        [_lamp((4.03, 1.2, -0.68), (1.0, 0.86, 0.63), (0.73, 0.011, 0.0735), 10.75),
         _lamp((-3.25, 1.6, -0.69), (0.69, 0.55, 0.43), (0.89, 0.017, 0.0565), 11.5),
         _sun(0x3000, 0x1600, (0.3, 0.51, 0.49)), _sun(0xFA00, 0x2C00, (0.48, 0.33, 0.27))],
        (94.0, (255, 255, 255), 19.9, (51, 94, 88), 2.1, 0.44),
        (0.38, 0.385, 0.39), [_sun(0, 0x0C00, (0.85, 0.85, 0.76)), _sun(0x0400, 0x8C00, (0.37, 0.42, 0.49)),
                              _sun(0x0200, 0x5400, (0.41, 0.4, 0.28)), _sun(0x0400, 0xD400, (0.31, 0.39, 0.49))],
        ((0.65, 0.65, 0.65), (0.9, 0.9, 0.9), 3.7)),
    "RAY": _ray_lighting(),
    "KYR": _lighting(
        (0.33, 0.34, 0.35), (0.25, 0.31, 0.32),
        [_sun(0x2A00, 0x4A00, (1.0, 1.0, 1.0)), _sun(0xFA00, 0x0A00, (0.43, 0.41, 0.44)),
         _sun(0xEC00, 0xA600, (0.25, 0.25, 0.25)), _sun(0x4200, 0x6C00, (0.3, 0.28, 0.25))],
        (71.0, (145, 75, 0), 25.0, (145, 75, 0), -35.0, 0.5),
        (0.32, 0.32, 0.32), [_sun(0x0200, 0x5600, (0.66, 0.68, 0.75)), _sun(0xF800, 0xDC00, (0.25, 0.25, 0.48)),
                             _sun(0x0400, 0x9E00, (0.38, 0.36, 0.34)), _sun(0x0200, 0x2600, (0.45, 0.45, 0.26))]),
    # Scenery 0x82c35360, fighters 0x82c38198, fog 0x82c340e8, glow 0x826310f8.
    "MK": _lighting(
        (0.44, 0.4, 0.4), (0.36, 0.4, 0.44),
        [_sun(0x0C00, 0x9000, (1.44, 1.38, 1.34)), _sun(0x3000, 0x9600, (1.0, 0.98, 0.9)),
         _sun(0x8C00, 0xC200, (0.3, 0.34, 0.38)), _sun(0x0200, 0xEA00, (0.32, 0.34, 0.4))],
        (1279.6, (200, 235, 255), 28.3, (116, 180, 179), 12.6, 0.2),
        (0.4, 0.4, 0.4), [_sun(0, 0x9400, (1.01, 0.97, 0.93)), _sun(0x0200, 0x1400, (0.6, 0.65, 0.7)),
                          _sun(0x0400, 0xD400, (0.47, 0.47, 0.36)), _sun(0x0400, 0x5200, (0.47, 0.47, 0.42))],
        ((0.9, 0.9, 0.9), (0.2, 0.2, 0.2), 5.2)),
    # 0x82c35aa0, 0x82c388d8, 0x82c34228; no glow.
    "MK2": _lighting(
        (0.4, 0.4, 0.4), (0.34, 0.36, 0.38),
        [_sun(0x0800, 0x9800, (1.13, 1.08, 1.05)), _sun(0x4200, 0x2800, (0.9, 0.83, 0.72)),
         _sun(0x7E00, 0xAA00, (0.38, 0.5, 0.48)), _sun(0x0200, 0xEA00, (0.22, 0.26, 0.3))],
        (630.0, (80, 130, 198), 330.0, (118, 160, 190), 30.5, 0.1),
        (0.39, 0.39, 0.39), [_sun(0, 0x9400, (1.12, 1.05, 1.0)), _sun(0x0200, 0x1400, (0.6, 0.65, 0.7)),
                             _sun(0x0400, 0xD400, (0.67, 0.67, 0.56)), _sun(0x0400, 0x5200, (0.65, 0.65, 0.6))]),
}
# For a stage not measured yet: a soft light from above.
_DEFAULT_LIGHTING = _lighting(
    (0.4, 0.4, 0.4), (0.3, 0.3, 0.3), [_sun(0x3000, 0x2000, (1.0, 1.0, 1.0)), _sun(0x2000, 0xA000, (0.5, 0.5, 0.5))],
    (10000.0, (0, 0, 0), 5000.0, (0, 0, 0), 5000.0, 0.0),
    (0.38, 0.38, 0.38), [_sun(0x1600, 0, (0.95, 0.95, 0.95)), _sun(0xCE00, 0, (0.3, 0.3, 0.3))])

# "shadow": how much of the floor's light a fighter's shadow takes, measured in DOA4 frames.
# "room": the camera stays between the walls, as DOA4's does (0x8231f450), and under this height.
# shortcut: heights chosen to clear the ceiling (KYR, 3.0) and the partitions that hang between the
# Dojo's rooms (NY, 2.42). DOA4's own limits, if it has any here, were not found.
DOA4_STAGE_META: Dict[str, Dict[str, object]] = {
    "AQU": {"name": "DOA4 Tatami", "shadow": 0.45, "thumbnail_stage_id": 15},
    "KYR": {"name": "DOA4 Kyoto Room", "thumbnail_stage_id": 8, "fade_walls": True, "room": 2.7},
    "POL": {"name": "DOA4 Opera House", "shadow": 0.0, "sfx_bank_stage_id": 11, "thumbnail_stage_id": 10,
            "fade_walls": True},
    # The origin is on the median. The fight is in the lane beside it.
    "CP": {"name": "DOA4 Casino Street", "shadow": 0.4, "origin": (4.4, 0.1, 0.0), "fade_walls": True},
    # A hard hit into the revolving wall goes through it, and the fight goes on there (0x82652b10, 0x826529e8, without a
    # shift: 0x82c2a368). DOA4 puts the fighter 0.9 m past it (0x82652e10) and the other one 1.8 m from them
    # (0x82652ec8), here on the wall's side.
    "NY": {"name": "DOA4 Dojo", "room": 2.3, "transitions": [
        {"from_area": 1, "mode_override": 0, "land": [1.0, 3.0, -9.05, -8.95], "follow": [0.9, 3.1, -8.9, -8.6]},
        {"from_area": 0, "mode_override": 0, "land": [1.0, 3.0, -7.05, -6.95], "follow": [0.9, 3.1, -7.5, -7.2]}]},
    "RAY": {"name": "DOA4 The Crash Club", "fade_walls": True},
    "TS2": {"name": "DOA4 Temple Hall", "shadow": 0.45, "fade_walls": True},
    # The street and the beach below it are two stages. A fall enters the beach's area 2 or 3 in the other slot
    # (doa4_collision.AREAS), without a shift: both have the same coordinates.
    "MK": {"name": "DOA4 Seaside Market", "shadow": 0.65, "partner": "doa4-mk2", "transitions": [
        {"from_area": 1, "mode_override": 2}, {"from_area": 3, "swap_slot": 1},
        # DOA2U's bodies roll past the stairs' side walls, which would land them behind the beach's.
        # Normal stairs drops already cross zone 7 south of z=-21.5 (inside the beach north wall).
        {"from_area": 2, "swap_slot": 1, "land": [-8.5, 3.0, -27.0, -21.5]}]},
    "MK2": {"name": "DOA4 Seaside Market Beach", "shadow": 0.65, "lower": True,
            # Landing strip south of the beach north wall (-20.83) and protruding pillar (-23.41), north of the loungers (-27.8).
            # Used by bounce_update's single-arc awning bounce and by railing ledge throws (mode_override 0).
            # posts: the palms and loungers that 0x82645e90 keeps a body off.
            "transitions": [{"from_area": 4, "mode_override": 0, "land": [9.5, 29.5, -26.2, -26.0],
                             "posts": [10.0, 16.5, 22.5, 27.5]}]},
}

# DOA4 Stage Select thumbnails in spr.afs (spStgN.xpr 4:3, spStgW.xpr 16:9).
# Each pair is (texture_pair_index, y_offset) for a 160x96 Group 8 sprite
# (sprite defs at 0x82c5e5b8; stage select table at 0x82c22ac8). TS2 and KYR
# are non-selectable sub-areas in DOA4, and POL (stage id 0x1c) is not on its menu either:
# none has a Stage Select picture on disc. 0x82c1a6c8 + 8 * stage id is the stage's own code.
DOA4_STAGE_THUMBNAILS: Dict[str, Tuple[int, int]] = {
    "RAY": (9, 0),    # stage id 0x24 (The Crash Club)
    "CP": (6, 96),    # 0x0008000f, stage id 0x11 (Gambler's Paradise)
    "NY": (7, 96),    # 0x00080011, stage id 0x0f (Ninja Hideout)
    "MK": (5, 0),     # 0x0008000c, stage id 0x0e (Seaside Market)
    "AQU": (10, 96),  # 0x00080017, stage id 0x17 (Tatami)
}
_DOA4_THUMB_CROP_X = 12   # 135x96 interior inside 160x96: exact 90:64 ratio, clear of DOA4's corner mask
_DOA4_THUMB_CROP_W = 135
_DOA4_THUMB_H = 96
_DOA4_THUMB_WIDE_W = 180  # 135 * 4/3: natural square-pixel 1.875:1 width of spStgW.xpr


def _png_chunk(tag: bytes, payload: bytes) -> bytes:
    return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)


def encode_png_rgba(width: int, height: int, rgba: bytes) -> bytes:
    """Encode row-major RGBA8888 pixels as a PNG file (stdlib only)."""
    stride = width * 4
    rows = bytearray()
    for y in range(height):
        rows.append(0)
        rows.extend(rgba[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + _png_chunk(b"IHDR", ihdr)
            + _png_chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + _png_chunk(b"IEND", b""))


def _resize_rgba_x(rgba: bytes, src_w: int, dst_w: int, height: int) -> bytes:
    """Linearly resample row-major RGBA8888 along X (used to un-squeeze spStgW 135->180)."""
    out = bytearray(dst_w * height * 4)
    scale = src_w / dst_w
    for y in range(height):
        src_row = y * src_w * 4
        dst_row = y * dst_w * 4
        for dx in range(dst_w):
            fx = max(0.0, min(src_w - 1.0, (dx + 0.5) * scale - 0.5))
            x0 = int(fx)
            x1 = min(src_w - 1, x0 + 1)
            t = fx - x0
            s0 = src_row + x0 * 4
            s1 = src_row + x1 * 4
            d = dst_row + dx * 4
            for c in range(4):
                out[d + c] = int(round(rgba[s0 + c] * (1.0 - t) + rgba[s1 + c] * t))
    return bytes(out)


def extract_doa4_thumbnail(xpr2_buf: bytes, pair_index: int, y_offset: int, widescreen: bool) -> bytes:
    """Decode one 160x96 DOA4 spStgN/spStgW thumbnail to a square-pixel PNG."""
    info = inspector.parse_xpr2(xpr2_buf)
    idx_slot = pair_index * 2
    if idx_slot + 1 >= len(info.textures):
        raise ValueError(f"Thumbnail pair {pair_index} out of range ({len(info.textures)} textures)")
    ti, tp = info.textures[idx_slot], info.textures[idx_slot + 1]
    if ti.format_code != 0x02 or tp.format_code != 0x06:
        raise ValueError(f"Unexpected DOA4 thumbnail formats ({ti.format_name}, {tp.format_name})")
    data_base = 12 + struct.unpack_from(">I", xpr2_buf, 4)[0]
    iw, ih = ti.width, ti.height
    raw_i_size = (align_up(iw, 32) * align_up(ih, 32)) if ti.tiled else (iw * ih)
    raw_i = xpr2_buf[data_base + ti.data_offset : data_base + ti.data_offset + raw_i_size]
    idx_lin = untile_x360_2d(raw_i, iw, ih, 1, 1) if ti.tiled else raw_i
    pw, ph = tp.width, tp.height
    raw_p_size = (align_up(pw, 32) * align_up(ph, 32) * 4) if tp.tiled else (pw * ph * 4)
    raw_p = xpr2_buf[data_base + tp.data_offset : data_base + tp.data_offset + raw_p_size]
    pal_lin = untile_x360_2d(raw_p, pw, ph, 1, 4) if tp.tiled else raw_p
    palette = []
    for i in range(256):
        dw = struct.unpack_from(">I", pal_lin, i * 4)[0]
        palette.append(((dw >> 16) & 0xFF, (dw >> 8) & 0xFF, dw & 0xFF, (dw >> 24) & 0xFF))
    cropped = bytearray(_DOA4_THUMB_CROP_W * _DOA4_THUMB_H * 4)
    for y in range(_DOA4_THUMB_H):
        sy = y_offset + y
        if sy >= ih:
            break
        row_off = sy * iw
        dst_off = y * _DOA4_THUMB_CROP_W * 4
        for x in range(_DOA4_THUMB_CROP_W):
            r, g, b, a = palette[idx_lin[row_off + _DOA4_THUMB_CROP_X + x]]
            cropped[dst_off + x * 4 : dst_off + x * 4 + 4] = bytes((r, g, b, a))
    if widescreen:
        wide_rgba = _resize_rgba_x(bytes(cropped), _DOA4_THUMB_CROP_W, _DOA4_THUMB_WIDE_W, _DOA4_THUMB_H)
        return encode_png_rgba(_DOA4_THUMB_WIDE_W, _DOA4_THUMB_H, wide_rgba)
    return encode_png_rgba(_DOA4_THUMB_CROP_W, _DOA4_THUMB_H, bytes(cropped))


def _write_external_thumbnail(src_path: Path, dst_path: Path, widescreen: bool) -> None:
    """Copy or convert an external image into a compact square-pixel PNG for a stage bundle."""
    raw = src_path.read_bytes()
    try:
        from PIL import Image
    except ImportError:
        if not raw.startswith(b"\x89PNG\r\n\x1a\n"):
            raise ValueError(f"{src_path} is not a PNG and Pillow is not installed to convert it")
        dst_path.write_bytes(raw)
        return
    with Image.open(src_path) as im:
        rgba = im.convert("RGBA")
        target_w, target_h = (240, 128) if widescreen else (180, 128)
        target_aspect = target_w / target_h
        w, h = rgba.size
        src_aspect = w / h
        if src_aspect > target_aspect:
            crop_w = max(1, int(round(h * target_aspect)))
            x0 = (w - crop_w) // 2
            rgba = rgba.crop((x0, 0, x0 + crop_w, h))
        elif src_aspect < target_aspect:
            crop_h = max(1, int(round(w / target_aspect)))
            y0 = (h - crop_h) // 2
            rgba = rgba.crop((0, y0, w, y0 + crop_h))
        if rgba.size[0] > target_w or rgba.size[1] > target_h:
            rgba = rgba.resize((target_w, target_h), Image.Resampling.LANCZOS)
        rgba.save(dst_path, format="PNG")

# The Casino's cars by the objects each one draws, with the glass last, and what drives them.
CAR_WHEEL = 0x184
CARS = ((0x158, 0x159, 0x15A, 0x110), (0x15E, 0x110), (0x17E, 0x180, 0x181, 0x17F), (0x166, 0x168, 0x167))
CAR_OBJECTS = {"CP": {CAR_WHEEL}.union(*CARS)}

# Objects DOA4 draws in turn (the Casino's are at 0x825b3968 and 0x825a5430): updates a loop takes, the
# objects, the position and turn of those not modelled in place, and where they show if not both in
# the scene and in the wet road's mirror image.
# shortcut: DOA4 crossfades the last few updates of the screens' pictures; these cut.
FLIPBOOKS = {"CP": (
    (40, (0x124, 0x123), None), (40, (0x122, 0x121), None), (40, (0x16C, 0x16B), None), (40, (0x163, 0x162), None),
    (20, (0x18B, 0x18A), None), (180, (0xFA, 0xF5, 0xF7, 0xF4, 0xF9, 0xF8, 0xF6, 0xF3, 0xF3), None),
    (60, (0xFB, 0xFC, 0xFD), None), (270, (0xFF, 0x100, 0x101), None), (120, (0x140, 0x141, 0x142, 0x143), None),
    (90, (0x133, 0x134, 0x135, 0x136, 0x137, 0x138), None), (480, (0x126, 0x127), None),
    (240, (0x146, 0x147, 0x148, 0x149), None),
    (330, (0x108,) + (0x102,) * 6 + (0x105,) * 10 + (0x108,) * 5, None, "scene"),
    (330, (0x109,) + (0x103,) * 6 + (0x106,) * 10 + (0x109,) * 5, None, "scene"),
    (330, (0x10A,) + (0x104,) * 6 + (0x107,) * 10 + (0x10A,) * 5, None, "mirror"),
    # The mirror's plain copy of the street's lit parts, and the median sign's message.
    (1, (0x15F,), None, "mirror"), (1, (0x17B,), None, "mirror"), (1, (0x160,), None),
    (60, tuple(range(0xBB, 0xD9)), None),
    # shortcut: DOA4 turns this flame to the camera. It faces the arena.
    (92, tuple(range(0x8D, 0xBB)), ((-47.0, 11.5, -4.0), 90.0)),
), "RAY": (
    # Overhead structures rotating +/-0.1 deg/update around Y (DOA4 0x826866d0, 0x822ab070).
    (1, (193,), None, "spin", (0.0, 0.1, 0.0)),
    (1, (203,), None, "spin", (0.0, 0.1, 0.0)),
    (1, (153,), None, "spin", (0.0, 0.1, 0.0)),
    (1, (141,), None, "spin", (0.0, -0.1, 0.0)),
)}
# The sheet of rain water under the street, and the images of ripples it shows in turn. The street's
# opacity lets it through in the puddles.
WET_ROADS = {"CP": (0x183, range(122, 146))}


class _Sea(NamedTuple):
    """DOA4's sea (pixel shader 0x8216fcf0, its copy 0x82172520): a reflection that a normal map bends."""
    object: int
    reflection: int  # the texture it shows; a mirror image takes the place of the beach's blank one
    bumps: range     # normal maps in turn, three updates each
    opacity: float
    bend: float
    fresnel: float
    power: float
    light: Tuple[float, float, float]  # the direction to it
    color: Tuple[float, float, float]
    under: Tuple[int, ...]  # blended objects that DOA4 draws before it, in that order (0x82630b00, 0x82646b20)
    waves: int = 0   # updates from one wave that runs in to the next
    mirrored: Tuple[int, ...] = ()  # what the mirror image shows
    mirror_y: float = 0.0


# Numbers at 0x82f4e770 and 0x82f4e910; the waves' 12.5 m and 0.05 m per update at 0x82f57828 and 0x821b6080.
SEAS = {
    "MK": _Sea(334, 291, range(382, 399), 0.4, 1.0, 0.25, 15.0, (0.0, 0.4472, -0.8944), (1.0, 1.0, 1.0),
                 (106, 336, 104, 103, 107)),
    "MK2": _Sea(145, 420, range(512, 529), 0.9, 0.7, 0.2, 50.0, (-0.5145, -0.5145, 0.686), (0.78, 0.79, 0.8),
                 (27, 26, 147, 24, 28, 29), 250, (11, 12, 150, 151, 156, 157), -17.5),
    # The Dojo's pond, seen from the veranda (0x82653d38, 0x8243eac8). It shows the sky and the hills (0x82bbd3e4).
    "NY": _Sea(71, 199, range(705, 722), 0.8, 0.1, 0.0, 1.0, (0.0, 1.0, 0.0), (0.0, 0.0, 0.0), (), 0, (7, 10, 11, 12, 106), -10.339),
}
# Falling rain and mist curtains (DOA4 CP 0x825b92c8, 0x825b9508, 0x825b9b00): cylinder and flat sheet.
RAIN_OBJECTS = {"CP": (0x151, 0x152)}


class _SpectatorGroup(NamedTuple):
    root_obj: int
    clips: Tuple[int, ...]  # entries of S*_DAT.BIN, played one after another
    instances: Tuple[Tuple[float, float, float, float], ...]
    orbit: Optional[Tuple[float, float, float]] = None  # (radius, yaw on it, degrees per update)


# Spectators and animals active during a fight, measured from DOA4's placement tables and static ctors
# (docs/stages.md, section 4.1). POL, NY, KYR and AQU have none during a fight.
# shortcut: CP omits the 2 off-street block walkers CP[28..29] (0x82bd0ae0); RAY's path0 (0x8350e8d0) slight
# +Z indent (R=9.63..11.30 m) is simplified to a circle at R=10.8 m. DOA4 picks a next clip by chance (CP's
# gamblers' clip 17 in 2 of 11, 0x825b6040); here the clips come in turn, so nothing needs a state.
# shortcut: CP's people by the street do not cheer at a hit (0x825b6228, SCP_DAT.BIN[15, 16, 18]).
SPECTATORS: Dict[str, Tuple[_SpectatorGroup, ...]] = {
    # CP: 28 spectators CP[0..27] from 0x82bd01c0 (init 0x825b8258, beh->anim 0x825b6040, SCP_DAT.BIN[2..21]).
    "CP": (
        _SpectatorGroup(0, (13,), ((-8.958, 0.12, -11.336, 90.0), (-8.958, 0.12, 1.115, 90.0),
                                    (-8.958, 0.12, 5.831, 90.0), (8.951, 0.12, -1.505, -90.0))),
        _SpectatorGroup(15, (12,), ((-8.958, 0.09, -18.001, 90.0), (8.951, 0.12, 5.517, -90.0))),
        _SpectatorGroup(30, (12,), ((-8.958, 0.12, 0.298, 90.0), (8.951, 0.12, -18.555, -90.0))),
        _SpectatorGroup(30, (13,), ((-8.958, 0.09, -12.927, 90.0), (-8.958, 0.12, 11.007, 90.0),
                                     (8.951, 0.09, 13.023, -90.0))),
        _SpectatorGroup(75, (12,), ((-8.958, 0.09, -9.337, 90.0), (-8.958, 0.09, 4.9, 90.0),
                                     (8.951, 0.0, -7.125, -90.0), (8.951, 0.0, 6.389, -90.0))),
        _SpectatorGroup(0, (3,), ((16.75, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(0, (4, 4, 4, 4, 17), ((34.5, 0.77, -7.6, 90.0), (16.25, 0.77, 4.22, 90.0), (18.83, 0.77, 3.34, 90.0))),
        _SpectatorGroup(30, (3,), ((23.01, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(30, (4, 4, 4, 4, 17), ((16.34, 0.77, 5.16, 90.0), (21.28, 0.77, 3.49, 90.0))),
        _SpectatorGroup(45, (2,), ((19.42, 0.77, -5.0, -45.0), (24.77, 0.77, -5.0, -45.0))),
        _SpectatorGroup(45, (5, 6), ((17.8, 0.77, 5.0, 180.0),)),
        _SpectatorGroup(75, (3,), ((17.73, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(75, (4, 4, 4, 4, 17), ((16.31, 0.77, 3.44, 90.0), (23.92, 0.77, 3.44, 90.0))),
    ),
    # RAY: 53 club-goers (38 standing at 0x82bb81c0..0x82bb8410, 15 walking on paths 0x8350e8d0/ec70/f110,
    # groups 0x82ecbfe8, anims 0x82ecbfb0, init 0x826884b8, SRAY_DAT.BIN[2..6]).
    "RAY": (
        _SpectatorGroup(0, (3,), (
            (-3.091, 0.053, -8.994, 18.0), (-1.192, 0.053, -9.383, 7.4), (0.716, 0.053, -9.448, -4.8),
            (7.13, 0.053, -6.161, -46.3), (8.995, 0.053, -3.076, -67.8), (7.943, 0.053, 5.149, -118.2),
            (6.516, 0.053, 6.839, -139.0), (4.095, 0.053, 8.53, -148.3), (-5.333, 0.053, 7.814, -211.6),
            (-7.937, 0.053, 5.127, -229.7), (-9.297, 0.053, -1.652, -276.5), (-8.333, 0.053, -4.385, -293.1),
        )),
        _SpectatorGroup(15, (3,), (
            (-2.606, 0.053, -9.143, 18.0), (0.141, 0.053, -9.493, 4.3), (2.529, 0.053, -9.12, -17.2),
            (7.56, 0.053, -5.646, -53.7), (9.163, 0.053, -2.499, -72.7), (7.313, 0.053, 5.991, -123.5),
            (5.689, 0.053, 7.567, -141.8), (-4.084, 0.053, 8.543, -203.1), (-6.986, 0.053, 6.374, -220.9),
            (-9.401, 0.053, -0.394, -264.7), (-9.171, 0.053, -2.235, -284.4), (-8.069, 0.053, -4.902, -293.1),
        )),
        _SpectatorGroup(30, (3,), (
            (-1.731, 0.053, -9.31, 18.0), (1.367, 0.053, -9.366, -7.5), (3.038, 0.053, -8.938, -17.2),
            (8.463, 0.053, -4.24, -58.9), (9.349, 0.053, -0.97, -82.7), (6.897, 0.053, 6.458, -133.6),
            (5.178, 0.053, 7.911, -148.3), (-4.595, 0.053, 8.301, -207.5), (-7.349, 0.053, 5.961, -229.7),
            (-9.388, 0.053, -0.964, -274.6), (-8.804, 0.053, -3.406, -288.1), (-7.019, 0.053, -6.294, -303.6),
        )),
        _SpectatorGroup(45, (5,), ((1.793, 0.023, 12.182, -211.5), (-1.813, 0.023, 12.148, -176.9))),
        _SpectatorGroup(60, (6,), tuple((0.0, -0.24, 0.0, i * 72.0) for i in range(5)), orbit=(10.8, 180.0, 0.1017)),
        _SpectatorGroup(75, (6,), tuple((0.0, -0.24, 0.0, i * 72.0 + 18.0) for i in range(5)), orbit=(13.0, 0.0, -0.0845)),
        _SpectatorGroup(90, (6,), tuple((0.0, -0.24, 0.0, i * 72.0 + 36.0) for i in range(5)), orbit=(8.534, 0.0, -0.1287)),
    ),
    # TS2: 16 of the 20 Japanese macaques (0x82f3cb30..cfe0, ctors 0x82b39050..9668, anims 0x82161710..18 /
    # 0x821612fc, STS2_DAT.BIN[3..42]). Each plays one clip over and over (0x8270e508). HOPPERS has the others.
    "TS2": (
        _SpectatorGroup(0, (12,), (
            (-5.769, 4.32, -5.932, 69.2), (-8.206, 4.234, -0.467, 86.5), (4.008, 5.362, -1.49, 270.3),
            (0.115, 4.649, -11.609, -0.1), (7.428, 0.995, -3.598, -61.9),
        )),
        _SpectatorGroup(0, (13,), (
            (-6.567, 2.513, 1.903, 115.9), (-2.767, 5.352, 3.555, 115.9), (-2.312, 5.352, 1.355, 115.9),
            (1.197, 4.49, -11.588, -22.9), (9.136, 1.901, 0.488, -73.4), (2.366, 5.352, 1.642, 227.4),
        )),
        _SpectatorGroup(0, (14,), (
            (-3.262, 5.362, -1.199, 131.0), (0.377, 5.362, -0.541, 172.0),
            (2.684, 5.362, -1.007, 93.6), (0.024, 2.197, -8.55, -0.1),
        )),
        _SpectatorGroup(0, (8,), ((5.634, 3.2, -4.087, -61.9),)),
    ),
}


class _Hopper(NamedTuple):
    clip: int
    home: Tuple[float, float, float, float]  # x, y, z, yaw
    refuge: Tuple[float, float, float, float]
    turn: float  # radians they turn in each of 10 updates to leave
    leave: Tuple[float, float, float]  # how far they move in each of 15 updates on the way there and back
    come: Tuple[float, float, float]


# TS2's other 4 macaques (0x82f3d2b0, 0x82f3d740, 0x82f3ddb0, 0x82f3e420, built by 0x82b396d0..0x82b3c140). When a fighter
# comes within 1 m they jump down behind the ledge, and climb back when both are 1.5 m away (0x8270ec20).
HOPPERS: Dict[str, Tuple[_Hopper, ...]] = {"TS2": (
    _Hopper(12, (-4.55, 1.013, -4.1624, 69.23), (-5.7453, 0.4678, -4.9318, 69.23), 0.2, (0.04, 0.03, 0.0), (0.0225, -0.0134, 0.0115)),
    _Hopper(13, (4.1341, 1.0112, -5.1961, -61.89), (5.4997, 0.415, -5.5905, -61.89), 0.2, (0.04, 0.0266, 0.0), (-0.0235, -0.01, 0.0094)),
    _Hopper(9, (4.726, 1.0112, -3.703, -61.89), (5.8078, 0.4856, -3.713, -61.89), 0.235, (0.06, 0.0313, 0.0), (-0.0045, -0.0147, -0.0162)),
    _Hopper(11, (6.3797, 1.0112, -0.8057, -61.89), (7.7453, 0.2666, -1.2001, -61.89), 0.2, (0.04, 0.0167, 0.0), (-0.0235, 0.0001, 0.0094)),
)}
_HOP_CLIPS = (16, 17)  # down and up


def _spectator_roots(code: str) -> List[int]:
    return sorted({group.root_obj for group in SPECTATORS[code]})


# The updates in which an object's texture runs past once (signed U-scroll; per-submesh dicts give (slot0, slot1)):
# CP: median sign's message; RAY (0x82686268): outer/upper wall screens (145/147) and glass pillars (205..213).
SCROLLS: Dict[str, Dict[int, object]] = {
    "CP": {0x160: 512},
    "RAY": {145: 1024, 147: -1024, **{obj: {0: (-512, 64), 1: (512, -64)} for obj in range(205, 214)}},
}
# Secondary scenery rig assignment (1-based index into lighting.scenery.rigs): RAY's 28 neon/glass objects (0x82bb7cb8).
SCENERY_RIG_OBJECTS: Dict[str, Dict[int, int]] = {
    "RAY": {obj: 1 for obj in (*range(137, 142), 153, 192, *range(180, 192), *range(205, 214))},
}
# The beach's foam (0x82bbf1b0) and wet sand (0x82bbf3c0).
_FOAM = (*range(51, 61), 71, 82, 93, *range(96, 182), *range(61, 71), *range(72, 82), *range(83, 93), 94, 95)
_WET = (*range(19, 29), *range(30, 51))
# Animated texture-swap sequences (DOA4 0x82bb79c8 / 0x826866d0): {obj: {slot: (frames, step, phase)}}.
ANIMATED_TEXTURES: Dict[str, Dict[int, Dict[int, Tuple[Tuple[int, ...], int, int]]]] = {
    "RAY": {
        170: {0: (tuple(range(447, 597)), 2, 0), 1: (tuple(range(297, 447)), 2, 0)},
        145: {0: (tuple(range(597, 747)), 2, 0)},
        147: {0: (tuple(range(597, 747)), 2, 0)},
        **{obj: {1: (tuple(range(6, 36)), 4, (i * 5) % 30)} for i, obj in enumerate(range(180, 192, 2))},
        **{obj: {1: (tuple(range(38, 70)), 2, (i * 5) % 32)} for i, obj in enumerate(range(181, 192, 2))},
    },
    "MK2": {28: {0: (_FOAM, 2, 0)}, 29: {0: (_FOAM, 2, 65)}, **{obj: {0: (_WET, 1, 0)} for obj in (26, 125, 129)}},
}
# Moving additive projected spotlights (DOA4 RAY 0x82689548..0x8268a3c0, Obj 146, textures 72..296).
PROJECTORS: Dict[str, Dict[str, object]] = {
    "RAY": {
        "object": 146,
        "textures": tuple(range(72, 297)),
        "origin": (0.0, 0.0, 0.0),
        "target_y": 3.5,
        "dist_min": 12.0, "dist_max": 16.0, "half_size": 2.0,
        "vel_min": 0.003, "vel_max": 0.0033, "init_vel_max": 0.006, "step": 2,
        "sequences": ((0, 75), (75, 75), (150, 75)),
        "lights": (
            {"base": (0.3, 0.1, 0.1, 0.6), "amp": (0.25, 0.1, 0.4, 0.0), "period": 640.0},
            {"base": (0.1, 0.3, 0.1, 0.6), "amp": (0.4, 0.25, 0.1, 0.0), "period": 720.0},
        ),
    },
}
# Scenery at DOA4's origin that is no loose prop: that sign.
IN_PLACE = {"CP": {0x172}}
# What a fighter thrown into the Crash Club's wall sets off (0x8268c650, 0x82ecc788): six pieces of glass, a white
# flash and a disc of lightning with one of 8 textures.
_RAY_SHARDS, _RAY_FLASH, _RAY_LIGHTNING = tuple(range(114, 120)), 122, 133
_RAY_LIGHTNING_TEXS = tuple(range(761, 769))
_RAY_BURST = {*_RAY_SHARDS, _RAY_FLASH, _RAY_LIGHTNING}
# Objects in Hie that DOA4 never draws in the room pass (RAY 105..134 are dummy texture-holder strips and
# wall-hit sparks; 143, 196, 197 are absent from 0x826846f8). Obj 146 is driven by PROJECTORS.
# CP 0x6A..0x7E: unused water-ring quads; 0xDA..0xF1: dummy carriers for wet-road ripple textures 122..145.
# AQU 0: a sky dome that DOA4 draws but its fog hides.
def _ids(ranges: str) -> set:
    pairs = (part.partition("-") for part in ranges.split(","))
    return {i for low, _, high in pairs for i in range(int(low), int(high or low) + 1)}


SKIP_OBJECTS = {
    "AQU": {0},
    # The screens as unbroken pairs, over those that fall (_NY_SCREENS).
    "NY": set(range(47, 55)) | {85, 90, 95, 103, 104, 105},
    "RAY": set(range(105, 135)) - _RAY_BURST | {143, 196, 197},
    "CP": set(range(0x6A, 0x7F)) | set(range(0xDA, 0xF2)),
    # Seaside Market: story props, actors' parts, broken stalls and loose goods, birds, frames, unused coarse twins.
    "MK": _ids("0-80,82,83,85,87,90,100,101,111,112,114,116-120,122,123,128,129,133,134,136,138,140,142,144,146,148,150,"
               "152,153,160-192,197-200,210-262,270-277,279-285,287-291,297-302,305,306,309,312,315,318,321-323,325-333,"
               "335,341,344-346,351,353,355-357,359,360,362,364,370-372,375,377,379,381-438,440-475,477"),
    "MK2": _ids("0-2,5,7,14-16,18,30,44-91,134,135,137,138,140,143,144,146,152,159-161"),
}
# Blended objects that hide what is behind them: the sea, sorted by its middle, would cover the palms' trunks.
DEPTH_WRITERS = {"MK2": {139}}
# Unlit textures drawn darker than DOA4 has them. DOA2U's fall camera looks down on the white plaster along
# Seaside Market's stairs, and the stage's glow, which takes 0.9 and more, would burn it out.
# shortcut: any amount up to 0.9 stops the glow; this one is chosen to match the steps' mortar.
DIMMED = {"MK": {57: 0.85}}
# Shared fighter floor-dust particles (DOA4 0x82706050): (scale from 0x82ba5ef0, RGB tint from 0x82ba5ff8).
FLOOR_DUST: Dict[str, Tuple[float, Tuple[int, int, int]]] = {
    "AQU": (0.35, (255, 235, 210)),
    "NY": (0.35, (255, 235, 210)),
    "TS2": (0.70, (205, 190, 170)),
    "MK": (0.70, (215, 215, 215)),
    "MK2": (0.70, (215, 215, 215)),
}
SYNTH_DUST_TEX = -1

# Seaside Market: what DOA4's code places, as (object, (x, y, z, rx, ry, rz)). The street's carts (0x82630668), pennants
# and flags; the beach's cart, loungers, flags and palms (0x82644ca0), a palm being a trunk with its fronds (0x82a8c600).
_MK2_FRONDS = (
    (0.0883, 7.8474, -0.117, 0.4167, 2.7494, 0.0088), (-0.0587, 7.806, -0.2678, -0.3035, 3.4308, -0.079),
    (0.0075, 7.9425, -0.111, -0.343, 2.5161, 0.0523), (0.2133, 7.9246, -0.05, -0.0426, 2.4494, -0.1611),
    (0.0854, 7.8268, -0.079, 0.6596, 2.0541, 0.0848), (0.193, 7.8012, -0.0907, -1.3158, 1.8696, -0.8875),
    (0.1103, 7.7479, 0.0898, -3.4157, 2.2868, -3.1683), (-0.0394, 7.8298, -0.0878, -3.1122, 2.6701, -3.1374),
    (-0.0633, 7.793, 0.1874, -3.7909, 3.5018, -3.1297), (0.0421, 7.7712, -0.0983, -2.8362, 3.8621, -3.1158),
    (0.0687, 7.793, 0.0265, -3.545, 4.935, -3.2684), (0.0175, 7.6114, -0.0108, 0.1884, 3.5165, -0.2066),
    (0.0203, 7.7953, 0.0755, -2.6824, 2.8823, -3.123), (0.0439, 7.6535, 0.0663, -2.7591, 2.0934, -3.1674),
    (-0.0513, 7.793, 0.1765, -3.173, 3.3444, -3.135), (0.0437, 7.6429, 0.0265, 0.4808, 4.9672, -6.8842),
    (-0.1649, 7.6788, 0.0735, 2.1553, 4.148, -1.7453), (0.0175, 7.6114, 0.0028, -0.2094, 4.1087, 0.7185),
)
_MK2_BENT_FRONDS = (
    (0.0883, 5.4628, 9.8864, 0.2291, 2.7541, -0.0626), (-0.0587, 5.4214, 9.7356, -0.4845, 3.44, -0.0265),
    (0.0075, 5.4214, 9.8108, -1.1679, 2.4647, -0.2196), (0.0075, 5.5579, 9.8924, -0.557, 2.5179, -0.0732),
    (0.2133, 5.54, 9.9534, -0.2587, 2.4889, -0.2961), (0.0854, 5.4422, 9.9244, 0.2905, 2.0679, -0.2417),
    (0.193, 5.4166, 9.9127, -1.5709, 2.0174, -1.1259), (0.1103, 5.3633, 10.0932, -3.1535, 2.2993, -2.971),
    (-0.0394, 5.4452, 9.9156, -2.918, 2.6785, -3.0497), (-0.0633, 5.4084, 10.1908, -3.6056, 3.4982, -3.1949),
    (0.0421, 5.3866, 9.9051, -2.6063, 3.8534, -3.2672), (0.0687, 5.4084, 10.0299, -4.2626, 4.9758, -2.57),
    (0.0175, 5.2268, 9.9926, 0.0035, 3.5462, -0.1362), (0.0203, 5.4107, 10.0789, -2.5032, 2.8895, -3.0776),
    (-0.1867, 5.3968, 9.9887, -0.5079, 4.5593, 0.7309), (0.0439, 5.2689, 10.0697, -2.4191, 2.1146, -2.8738),
    (-0.0513, 5.4084, 10.1799, -2.9959, 3.3425, -3.1706), (0.0437, 5.2583, 10.0299, 0.8745, 5.0926, -7.2595),
    (-0.041, 5.2689, 10.0147, -1.205, 1.7055, -1.8051), (-0.1649, 5.2942, 10.0769, 2.2333, 4.3178, -1.8148),
    (0.0175, 5.2268, 10.0062, -0.406, 3.9842, 0.8736),
)


def _palm(trunk: int, fronds, *place: float) -> Tuple[Tuple[int, Tuple[float, ...]], ...]:
    at = _euler_xyz_mat4(*place[3:], *place[:3])
    return (trunk, at), *((141, _mat4_mul(_euler_xyz_mat4(*frond[3:], *frond[:3]), at)) for frond in fronds)


def _put(obj: int, x: float, y: float, z: float, rx: float = 0.0, ry: float = 0.0, rz: float = 0.0):
    return obj, _euler_xyz_mat4(rx, ry, rz, x, y, z)


# What fades out while it hides a fighter: DOA4's own volumes (an XVP block of S*_DAT.BIN, 0x82644ca0's records at +0x20), by
# number, the objects that go with them, and what code places there. Volumes past the camera's reach are left out, and
# none means it never fades.
class _FadeGroup(NamedTuple):
    volumes: Tuple[int, ...]
    objects: Tuple[int, ...] = ()
    placed: Tuple[Tuple[int, Tuple[float, ...]], ...] = ()
    sway: Optional[Tuple[Tuple[float, float, float], int]] = None  # degrees, and updates; it hangs from the first placed one
    palms: Tuple[Tuple[float, ...], ...] = ()  # those in it, whose leaves hide it too


# The street's ropes of little flags (0x82633508): the object, its place and its turn. The points they hang through are
# 0x82bc12e0. Two flags hang from each point but the ends, the second 0.75 m on.
_ROPES = ((201, 7.95, 3.0135, 1.5589, 1.6358), (202, 12.9771, 2.6793, 1.1809, 1.5867),
          (203, -6.4913, 3.7613, 4.9088, 1.9639), (204, -10.8436, 3.9305, 6.9219, 2.0447))
_ROPE_SAG = (0.01, -0.48, -0.93, -1.33, -1.68, -1.96, -2.2, -2.34, -2.41, -2.42, -2.4)
_PENNANTS = (((164, 0.0, 30.0, 0.0), (161, 0.75, 25.0, 20.0)), ((162, 0.0, 30.0, 0.0), (163, 0.75, 25.0, 20.0)))


_PENNANT_OBJECTS = {flag[0] for pair in _PENNANTS for flag in pair}


def _pennant_books(movers: Dict[int, List[int]]) -> List[Dict[str, object]]:
    """Each flag swings on its own, 3 degrees of the sine an update, 10 later at the next point and 150 at the next rope."""
    instances: Dict[Tuple[int, float], List[Dict[str, object]]] = {}
    for k, (_, x, y, z, yaw) in enumerate(_ROPES):
        rope = _euler_xyz_mat4(0.0, yaw, 0.0, x, y, z)
        points = [_mat4_mul(_euler_xyz_mat4(0.0, 0.0, 0.0, d, sag), rope)[12:15] for d, sag in enumerate(_ROPE_SAG)]
        for i in range(1, len(points) - 2):
            dx, dy, dz = (q - p for p, q in zip(points[i], points[i + 1]))
            along = _euler_xyz_mat4(math.atan2(-dy, math.hypot(dx, dz)), math.atan2(dx, dz), 0.0, *points[i])
            for obj, on, swing, later in _PENNANTS[i % 2]:
                at = _mat4_mul(_euler_xyz_mat4(0.0, math.pi / 2, 0.0, 0.0, 0.0, on), along)
                rot = math.atan2(at[6], at[10]), math.atan2(-at[2], math.hypot(at[0], at[1])), math.atan2(at[1], at[0])
                instances.setdefault((obj, swing), []).append({
                    "pos": [round(v, 4) for v in at[12:15]], "rot": [round(math.degrees(v), 3) for v in rot],
                    "phase": round((10 * i + 150 * k + later) / 3) % 120})
    return [{"frames": [model], "period": 1, "wobble": [swing, 0.0, 0.0], "wobble_period": [120, 0, 0], "instances": hung}
            for (obj, swing), hung in instances.items() for model in movers[obj]]


# The street's two balloon carts (0x82bc1440, 0x82bc1740): x, y, z on the cart and the colour. The first 10
# strings are 1.25 m long, the next 6 1 m and the others 1.5 m.
_MK_BALLOONS = (
    (-0.71, 1.29, -0.32, 5), (0.61, 1.3, -0.3, 0), (-0.05, 1.29, -0.31, 1), (0.78, 1.3, -0.31, 7), (0.67, 0.54, -0.3, 5),
    (-0.15, 0.55, -0.31, 7), (-0.73, 0.56, -0.31, 6), (-0.73, 0.55, 0.29, 0), (0.77, 0.54, 0.29, 0), (0.84, 0.55, -0.19, 8),
    (-0.6, 1.3, -0.31, 0), (0.42, 1.31, -0.31, 8), (0.28, 1.3, -0.31, 5), (0.26, 0.55, -0.3, 1), (0.82, 0.54, 0.24, 5),
    (0.84, 0.55, -0.13, 6), (0.75, 1.31, -0.31, 8), (0.32, 1.31, -0.3, 6), (0.74, 1.31, -0.31, 1), (0.08, 0.56, -0.31, 3),
    (0.85, 0.56, 0.25, 3), (0.71, 0.56, 0.29, 8), (0.83, 0.56, -0.17, 1), (0.36, 1.29, -0.32, 3),
)
_MK_BALLOON_COLOURS = (217, 211, 216, 214, 218, 212, 219, 215, 213)
# The beach stand's hang on seven ropes under its roof (from the constants at 0x822afd24): x and z of both ends, how many.
_MK2_BALLOON_ROPES = (
    (-8.719, -23.616, -3.58, -24.58, 13), (-8.112, -20.9, -3.148, -22.034, 12), (-8.346, -21.715, -3.332, -22.78, 12),
    (-8.689, -23.113, -3.437, -24.128, 13), (-8.36, -22.219, -3.237, -23.295, 12), (-8.004, -21.38, -2.986, -22.466, 12),
    (-8.513, -22.647, -3.346, -23.715, 12),
)
_MK2_PALMS = (
    (22.573, -17.056, -26.425, -0.1005, -0.6371, 0.0003), (10.324, -16.76, -26.441, 0.9415, -1.7436, -0.9586),
    (-0.15, -16.668, -26.88, -0.0945, 1.0425, -0.0456), (-9.55, -16.967, -27.961, -0.1044, -0.6122, 0.1017),
)
# The beach as the street shows it is one object. Its palms' leaves have a texture of their own.
_FAR_BEACH, _LEAVES, _FAR_LEAVES = 263, 381, -900
_PALM_SWAY = ((1.8, 0.0, 3.0), 1024)


class _Flags(NamedTuple):
    """Flags of one mesh that hang alike and wave as one cloth: its columns, the points that hold it, its weight and how it
    catches the wind (0x82633508, 0x82644ca0), the fade volume they go with, and the place of each. Their turns differ by a
    few degrees at most, so they share the cloth of the first."""
    objects: Tuple[int, ...]
    columns: int
    pins: Tuple[int, ...]
    gravity: float
    catch: float
    volume: Optional[int]
    places: Tuple[Tuple[float, ...], ...]


_FLAG_POSES = 60
FLAGS: Dict[str, Tuple[_Flags, ...]] = {
    "MK": (
        _Flags((156, 157), 13, (0, 6, 12), 0.0125, 1.0, 3, (
            (7.7218, 1.0547, -0.8297, -1.9145, 4.1137, 1.7074), (12.9707, 0.7362, -1.0271, -1.7863, 4.1197, 1.6012))),
        _Flags((158, 159), 13, (0, 6, 12), 0.0125, 1.0, 3, (
            (-7.3531, 1.6167, 2.8349, -2.376, 4.0062, 2.0788), (-11.9649, 2.0733, 4.7963, -2.4681, 3.9798, 2.1478))),
    ),
    # shortcut: DOA4 gives each beach flag a weight of its own (0.0092 to 0.0147, the small ones 0.0008 to 0.002); these
    # are the middle ones, and the flags only differ in when they move. A cloth for each would take 60 models more.
    "MK2": (
        _Flags(tuple(range(93, 101)), 14, (0, 84, 168), 0.012, 0.95, None, tuple((*at, 0.0, -1.277, 0.0) for at in (
            (-25.352, -10.475, -30.9), (-27.034, -10.475, -30.335), (-61.785, -9.762, -8.836), (-63.258, -9.689, -8.691),
            (44.908, -10.506, -25.783), (43.452, -10.396, -23.501), (44.245, -10.326, -24.207), (-23.924, -10.475, -31.357)))),
        _Flags(tuple(range(117, 123)), 9, (0, 63), 0.0014, 1.03, None, tuple(
            (7.639, y, -22.784, 0.0, -1.299, 0.0) for y in (-8.354, -8.831, -9.292, -9.742, -10.179, -10.625))),
    ),
}


def _flag_models(flags: _Flags, cand: List[object]) -> List[List[object]]:
    """The cloth to draw, one for each flag that can fade (those are drawn late, from what the model holds then), and its poses."""
    vb, ib, parts, _, binding = cand
    rows = [struct.unpack_from("<8f", vb, at) for at in range(0, len(vb), 32)]
    order = sorted(range(len(rows)), key=lambda i: (round(-rows[i][1], 2), rows[i][0]))
    turn = _euler_xyz_mat4(*flags.places[0][3:])
    rest = [tuple(sum(rows[i][k] * turn[4 * k + axis] for k in range(3)) for axis in range(3)) for i in order]
    poses = []
    for points in doa4_flags.loop(rest, flags.columns, flags.pins, flags.gravity, flags.catch, _FLAG_POSES):
        out = bytearray(vb)
        for i, *both in zip(order, points, doa4_flags.normals(points, flags.columns)):
            struct.pack_into("<6f", out, 32 * i, *(sum(v[axis] * turn[4 * k + axis] for axis in range(3)) for v in both for k in range(3)))
        poses.append([bytes(out), ib, parts, _vb_bounds(bytes(out)), binding])
    return [list(poses[0]) for _ in flags.places[: None if flags.volume is not None else 1]] + poses


def _flag_books(code: str, movers: Dict[int, List[int]]) -> List[Dict[str, object]]:
    books = []
    for i, flags in enumerate(FLAGS.get(code, ())):
        models = movers[_FLAG_MODELS - i]
        cloths, poses = models[:-_FLAG_POSES], models[-_FLAG_POSES:]
        hung: List[Dict[str, object]] = [
            {"pos": list(at[:3]), "rot": [round(math.degrees(v), 3) for v in at[3:]], "phase": 7 * n} for n, at in enumerate(flags.places)]
        if flags.volume is not None:
            wall = next(n for n, group in enumerate(FADE_GROUPS[code]) if group.volumes == (flags.volume,))
            for flag in hung:
                flag["fade_model"] = movers[_FADE_GROUP_MODELS - wall][0]
        for n, cloth in enumerate(cloths):
            books.append({"frames": poses, "period": doa4_flags.LOOP, "blend_into": cloth,
                          "instances": hung if len(cloths) == 1 else [hung[n]]})
    return books


FADE_VOLUMES_ENTRY = {"MK": 6, "MK2": 3, "NY": 3}
FADE_GROUPS: Dict[str, Tuple[_FadeGroup, ...]] = {
    "MK": (
        _FadeGroup((0,), (84, 124, 342, 347, 348)),
        _FadeGroup((2,), (81, 121, 338, 339, 343)),
        _FadeGroup((3,), (88, 296)),
        _FadeGroup((5,), (303,)),
        _FadeGroup((6,), (316, 317, 319, 320, 354, 366)),
        _FadeGroup((9,), (307, 308, 310, 311, 313, 314, 365)),
        _FadeGroup((13,), (109, 126)),
        _FadeGroup((16,), (131, 132, 209)),
        _FadeGroup((20,), (193,)),
        _FadeGroup((24,), (194,)),
        _FadeGroup((26,), (476,)),
        _FadeGroup((40,), (367,)),
        _FadeGroup((41,), (110, 127)),
        _FadeGroup((4, 3), (86, 337)),
        _FadeGroup((15, 5), (439,)),
        _FadeGroup((26, 5), (378,)),
        _FadeGroup((29, 2, 44), (340,)),
        _FadeGroup((27, 0, 28), (349,)),
        _FadeGroup((45, 1), (108, 125)),
        _FadeGroup((), (), tuple(_put(obj, x, y, z, 0.0, yaw) for obj, x, y, z, yaw in _ROPES)),
        _FadeGroup((), (_FAR_LEAVES,), palms=_MK2_PALMS),
    ),
    "MK2": (
        _FadeGroup((0,), (), (_put(20, 0.997, -17.177, -31.393, 0.1426, -2.9514, -0.0201),)),
        _FadeGroup((1,), (), (_put(20, 4.691, -16.806, -28.5, 0.0111, -3.2372, 0.0018),)),
        _FadeGroup((2,), (), (_put(21, 16.464, -17.021, -27.785, 0.0921, -3.0662, 0.0012),)),
        _FadeGroup((3,), (), (_put(22, 20.705, -17.174, -29.887, 0.0749, -3.359, 0.0267),)),
        _FadeGroup((4,), (), (_put(22, 27.813, -16.973, -27.526, 0.0787, -3.1639, -0.0036),)),
        _FadeGroup((6,), (43,)),
        _FadeGroup((7,), (13, 113, 115, 116, 131)),
        _FadeGroup((8,), (103, 112, 114)),
        _FadeGroup((9,), (111,)),
        *(_FadeGroup((10 + i,), (), _palm(139, _MK2_FRONDS, *palm), _PALM_SWAY, (palm,)) for i, palm in enumerate(_MK2_PALMS)),
        _FadeGroup((14,), (124,)),
        _FadeGroup((15,), (125, 126)),
        _FadeGroup((16,), (104, 107, 127)),
        _FadeGroup((17,), (128, 129)),
        _FadeGroup((18,), (102, 106)),
        _FadeGroup((19,), (130,)),
        _FadeGroup((20,), (154,)),
        _FadeGroup((21,), (155,)),
        *(_FadeGroup((), (), palm, _PALM_SWAY) for palm in (
            _palm(139, _MK2_FRONDS, -20.639, -17.037, -24.086, 0.0705, 1.0785, 0.0872),
            _palm(139, _MK2_FRONDS, -31.41, -16.95, -16.148, 0.1017, -2.1815, -0.0628),
            _palm(139, _MK2_FRONDS, -42.95, -16.94, -12.343, 0.1378, -3.1725, 0.0385),
            _palm(139, _MK2_FRONDS, -54.382, -16.94, -10.481, -0.0287, -4.625, -0.0068),
            _palm(142, _MK2_BENT_FRONDS, 35.574, -16.965, -22.503, -0.1512, 2.4816, -0.0932))),
    ),
}


# Balloons (0x82637f70, 0x8264cfc0), which come loose and fly away: what they are tied to (an object, x, y, z and its turn),
# DOA4's id of the wall whose hits they feel, their fade volume, the string's object, theirs with the string's foot and
# length, and the rest as custom_stage_loose.h has it. The flight was fitted to DOA4's balloons in its wind.
class _Balloons(NamedTuple):
    cart: Optional[int]
    place: Tuple[float, float, float, float]
    wall: int
    volume: int
    string: int
    items: Tuple[Tuple[float, ...], ...]
    rules: Dict[str, object]


def _cart_balloons(lower: float) -> Tuple[Tuple[float, ...], ...]:
    return tuple((_MK_BALLOON_COLOURS[colour], x, round(y - lower * (y > 1.0), 3), z, 1.25 if i < 10 else 1.0 if i < 16 else 1.5)
                 for i, (x, y, z, colour) in enumerate(_MK_BALLOONS))


_STREET_WIND = {"sound": "balloons", "lift": 0.000195, "drift": [0.000075, 0.00006], "drift_time": 430}
BALLOONS: Dict[str, Tuple[_Balloons, ...]] = {
    "MK": (_Balloons(478, (-4.149, -3.719, -6.112, 0.584), 0x07, 13, 220, _cart_balloons(0.0), _STREET_WIND),
           _Balloons(479, (17.654, -4.4, -9.987, 0.028), 0x12, 23, 220, _cart_balloons(0.3), _STREET_WIND)),
    # A fall down the stairs, or on along them, lets all of the stand's go.
    "MK2": (_Balloons(None, (0.0, 0.0, 0.0, 0.0), 0x00, 6, 51, tuple(
        (44 + (row * 3 + i) % 7, round(x0 + (x1 - x0) * i / (n - 1), 3), -13.549, round(z0 + (z1 - z0) * i / (n - 1), 3), 0.25)
        for row, (x0, z0, x1, z1, n) in enumerate(_MK2_BALLOON_ROPES) for i in range(n)),
        {"sound": "balloon_stand", "touch": True, "pop_sound": "balloon_pop", "fall_areas": [2, 5],
         "lift": 0.0001675, "drift": [0.0, -0.00013], "drift_time": 360}),),
}
# The coconut's object, and the palms that have two each; they hang 7.5 m up the trunk (0x8264f468).
COCONUTS = {"MK2": (138, _MK2_PALMS)}
_LOOSE_MODELS = -1600  # movers[_LOOSE_MODELS - object]


def _loose_objects(code: str) -> set:
    return ({obj for group in BALLOONS.get(code, ()) for obj in (group.cart, group.string, *(item[0] for item in group.items))
             if obj is not None} | ({COCONUTS[code][0]} if code in COCONUTS else set()))


def _loose(code: str, movers: Dict[int, List[int]], areas) -> Dict[str, object]:
    """effects.loose: the balloons and coconuts."""
    walls = areas[0]["wall_runs"]
    groups = []
    for group in BALLOONS.get(code, ()):
        cart = movers[_LOOSE_MODELS - group.cart] if group.cart is not None else []
        groups.append({
            "cart_models": cart, "pos": group.place[:3], "yaw": round(math.degrees(group.place[3]), 3),
            "string_model": movers[_LOOSE_MODELS - group.string][0], "walls": [*walls[group.wall], areas[0]["wall_count"]],
            "fade_model": cart[0] if cart else next(movers[_FADE_GROUP_MODELS - i][0] for i, other in enumerate(FADE_GROUPS[code])
                                                    if other.volumes == (group.volume,)),
            "items": [[movers[_LOOSE_MODELS - obj][0], *rest] for obj, *rest in group.items], **group.rules})
    if code == "MK":  # the iron fence at the bay and a door only sound (0x8263fe98), which a group without balloons does
        groups += [{"pos": at, "walls": [*walls[wall], areas[0]["wall_count"]], "sound": sound, "touch": True, "items": []}
                   for wall, sound, at in ((0x09, "fence", [22.6, -5.0, -5.0]), (0x8E, "door", [1.75, -2.5, 7.35]))]
    loose: Dict[str, object] = {"balloons": groups}
    if code in COCONUTS:
        coconut, palms = COCONUTS[code]
        loose.update(coconut_model=movers[_LOOSE_MODELS - coconut][0], palm_walls_of=areas[0]["wall_count"], palms=[{
            "foot": palm[:3], "top": [round(v, 3) for v in _mat4_mul(_euler_xyz_mat4(0, 0, 0, 0, 7.5, 0), _palm(0, (), *palm)[0][1])[12:15]],
            "walls": walls[doa4_collision.POLES + i]} for i, palm in enumerate(palms)])
    return loose


# People with a mind of their own (0x8263e648): the roots of their skeletons; who stands where: skeleton, wall id of the stall
# whose breaking startles them, x, y, z, yaw, and the idle clip with its updates; what they then do at random (no updates:
# nothing), and the clip in which they stand still now and then. The clips are entries of S*_DAT.BIN.
class _Actors(NamedTuple):
    roots: Tuple[int, ...]
    vendors: Tuple[Tuple[int, int, Tuple[float, ...], Tuple[int, int]], ...]
    reactions: Tuple[Tuple[int, int], ...]
    still: Tuple[int, int]
    chickens: Tuple[int, ...] = ()  # their skeleton's root, and the clips of what they do in custom_stage_actors.h's order


ACTORS: Dict[str, _Actors] = {
    "MK": _Actors((38, 17, 53), (
        (38, 0x1F, (-7.938, -3.646, 7.338, -158.1), (64, 122)), (17, 0x1B, (-3.679, -3.894, 5.661, -169.3), (63, 121)),
        (53, 0x11, (5.738, -4.16, 3.897, -170.6), (64, 122)), (17, 0x14, (10.74, -4.372, 3.204, -176.2), (63, 121)),
        (53, 0x17, (-7.564, -4.035, -5.502, -320.4), (64, 122)), (38, 0x01, (5.891, -4.527, -8.396, -377.4), (64, 122))),
        ((55, 586), (56, 0), (58, 1023), (59, 530), (61, 535), (62, 1300)), (56, 586),
        (0, 16, 17, 18, 33, 19, 20, 34, 21, 22, 23, 35, 24, 31, 32, 26)),
}
_ACTOR_MODELS = -2200  # movers[_ACTOR_MODELS - object]: a bone's
_CLIP_STEP = 4         # frames from one stored pose to the next


def _actor_clip(blob: bytes, bones: int, step: int = _CLIP_STEP) -> Dict[str, object]:
    """A clip of DOA4's as custom_stage_actors.h reads it: the root's place and each bone's turn as a quaternion."""
    count, size = struct.unpack_from(">2I", blob, 0)
    if count < 2 or size < 12 + 12 * bones or 8 + count * size > len(blob):
        raise ValueError("an actor's clip does not fit their skeleton")
    keys = []
    for frame in (*range(0, count - 1, step), count - 1):
        values = struct.unpack_from(f">{3 + 3 * bones}f", blob, 8 + frame * size)
        keys += [round(v * 2048) for v in values[:3]]
        for bone in range(bones):
            (sx, cx), (sy, cy), (sz, cz) = ((math.sin(v / 2), math.cos(v / 2)) for v in values[3 + 3 * bone : 6 + 3 * bone])
            keys += [round(v * 32767) for v in (sx * cy * cz - cx * sy * sz, cx * sy * cz + sx * cy * sz,
                                                cx * cy * sz - sx * sy * cz, cx * cy * cz + sx * sy * sz)]
    return {"frames": count, "step": step, "bones": bones,
            "keys": base64.b64encode(struct.pack(f"<{len(keys)}h", *keys)).decode("ascii")}


def _actor_rig(root: int, movers: Dict[int, List[int]], trees) -> Dict[str, object]:
    return {"models": [movers[_ACTOR_MODELS - obj][0] for obj, _, _ in trees[root]],
            "parents": [parent - root if parent >= 0 else -1 for _, parent, _ in trees[root]],
            "binds": [[round(v, 4) for v in bind] for _, _, bind in trees[root]]}


def _spectators(code: str, movers: Dict[int, List[int]], trees, dat: bytes) -> Dict[str, object]:
    """effects.actors of SPECTATORS and HOPPERS. "joints", for build_manifest, are where a clip's first pose has the bones."""
    roots, hoppers = _spectator_roots(code), HOPPERS.get(code, ())
    entries = sorted({clip for group in SPECTATORS[code] for clip in group.clips}
                     | {hopper.clip for hopper in hoppers} | set(_HOP_CLIPS if hoppers else ()))
    clips = []
    for entry in entries:
        blob = _dat_entry(dat, entry)
        # A monkey's limb turns up to 48 degrees in a frame of its short clips.
        clips.append(_actor_clip(blob, len(trees[roots[0]]), 1 if struct.unpack_from(">I", blob)[0] < 300 else 2))

    def joints(root: int, clip: int) -> List[Tuple[float, ...]]:
        pose = struct.unpack_from(f">{3 + 3 * len(trees[root])}f", _dat_entry(dat, clip), 8)
        return [m[12:15] for m in _eval_actor_bones(trees[root], pose).values()]

    crowds = []
    for n, group in enumerate(SPECTATORS[code]):
        length = sum(clips[entries.index(clip)]["frames"] for clip in group.clips)
        crowd = {"rig": roots.index(group.root_obj), "clips": [entries.index(clip) for clip in group.clips],
                 "members": [[x, y, z, yaw, (i * length // len(group.instances) + n * 17) % length, -1]
                             for i, (x, y, z, yaw) in enumerate(group.instances)],
                 "joints": joints(group.root_obj, group.clips[0])}
        crowd.update({"orbit": group.orbit[:2], "spin": group.orbit[2]} if group.orbit else {"clear": _SPECTATOR_CLEAR})
        crowds.append(crowd)

    def step(first: int, last: int, move=(0.0, 0.0, 0.0), turn: float = 0.0, own: int = 0, clip: Tuple[int, int, int] = (-1, 0, 0)):
        entry, start, blend = clip
        return [first, last, entries.index(entry) if entry >= 0 else -1, start, blend, *move, round(math.degrees(turn), 4), own]

    down, up = _HOP_CLIPS
    return {"rigs": [_actor_rig(root, movers, trees) for root in roots], "clips": clips, "crowds": crowds, "hoppers": [{
        "rig": 0, "clip": entries.index(h.clip), "joints": joints(roots[0], h.clip), "perches": [
            {"pos": h.home[:3], "yaw": h.home[3], "time": 100, "steps": [
                step(0, 0, clip=(up, 0, 0)), step(0, 9, turn=-0.0216), step(30, 44, h.come), step(60, 79, turn=0.0108, own=1),
                step(80, 80, clip=(h.clip, 0, 10)), step(80, 89, (-0.0036, 0.0746, 0.104), own=1)]},
            {"pos": h.refuge[:3], "yaw": h.refuge[3], "time": 160, "steps": [
                step(0, 0, clip=(down, 21, 8)), step(0, 9, turn=-h.turn), step(30, 44, h.leave, own=1),
                step(50, 69, turn=h.turn / 2, own=1), step(138, 138, (-2.131, -0.9951, 0.0039), own=1, clip=(h.clip, 0, 0))]},
        ]} for h in hoppers]}


def _actors(code: str, movers: Dict[int, List[int]], trees, dat: bytes) -> Dict[str, object]:
    """effects.actors: the skeletons, the clips they play and who they are."""
    spec = ACTORS[code]
    rigs = [_actor_rig(root, movers, trees) for root in (*spec.roots, *spec.chickens[:1])]
    people = sorted({clip for clip, time in (*spec.reactions, spec.still, *(vendor[3] for vendor in spec.vendors))})
    entries = [*people, *spec.chickens[1:]]
    walls = [item.wall for item in BREAKABLES[code]]

    def act(clip: Tuple[int, int]) -> List[int]:
        return [entries.index(clip[0]), clip[1]]

    actors = {"rigs": rigs, "clips": [_actor_clip(_dat_entry(dat, entry), len(rigs[-1 if n >= len(people) else 0]["models"]))
                                      for n, entry in enumerate(entries)],
            "reactions": [act(clip) for clip in spec.reactions],
            "vendors": [{"rig": spec.roots.index(root), "prop": walls.index(wall), "pos": at[:3], "yaw": at[3],
                         "idle": act(idle), "still": act(spec.still)} for root, wall, at, idle in spec.vendors]}
    if spec.chickens:  # 0x8263b580
        baskets = next(i for i, item in enumerate(BREAKABLES[code]) if item.load == "baskets")
        x, y, z = BREAKABLES[code][baskets].place[:3]
        actors["chickens"] = {
            "rig": len(rigs) - 1, "prop": baskets, "clips": [entries.index(clip) for clip in spec.chickens[1:]],
            "homes": [[round(x + bx + 0.05 * (i // 2 % 2 * 2 - 1), 3), y + by, round(z + bz + 0.05 * (i // 4 * 2 - 1), 3)]
                      for i in range(8) for bx, by, bz in (_BASKETS[i % 2],)],
            "scatter": [-10.5, 2.5, 5.0], "roam": [16.0, -3.0, 10.0]}
    return actors


def _gulls(code: str, movers: Dict[int, List[int]]) -> Dict[str, object]:
    return {"gull_frames": [movers[_GULL_MODELS - i][0] for i in range(39)], "flocks": [
        {"count": count, "center": center, "stretch": stretch, "turn": round(36408 * 360 / 65536, 2), "radius": radius, "height": height,
         "speed": speed} for count, center, stretch, radius, height, speed in GULLS[code][1]]}


_FADE_GROUP_MODELS = -300  # movers[_FADE_GROUP_MODELS - i] holds the i'th group
_FLAG_MODELS = -870


def _fade_group_objects(code: str) -> set:
    return {obj for group in FADE_GROUPS.get(code, ()) for obj in (*group.objects, *(obj for obj, _ in group.placed))}


# What a fighter knocked into it breaks in Seaside Market (0x8263fe98, 0x8264eac0): DOA4's id of its walls, its fade volume,
# its objects whole and broken, and for a cart where it stands and what it carries (doa4_market_goods.PARTS). A stall opens
# its walls, and its crates (doa4_market_goods.CRATES) burst.
class _Breakable(NamedTuple):
    wall: int
    volume: int
    whole: Tuple[int, ...]
    broken: Tuple[int, ...]
    load: str = ""
    place: Tuple[float, ...] = (0.0,) * 6  # x, y, z, rx, ry, rz


_BASKETS = ((0.0, 0.0, 0.0), (0.0, -0.067, -0.918))  # the chickens', from its place
BREAKABLES: Dict[str, Tuple[_Breakable, ...]] = {
    "MK": (
        _Breakable(0x11, 31, (91, 135, 350), (136, 351)),
        _Breakable(0x14, 30, (92, 137, 352), (138, 353)),
        _Breakable(0x02, 34, (93, 139), (140,)),
        _Breakable(0x17, 36, (94, 141), (142,)),
        _Breakable(0x16, 37, (95, 143), (144,)),
        _Breakable(0x01, 35, (96, 145), (146,)),
        _Breakable(0x1B, 32, (97, 147, 358), (148, 359)),
        _Breakable(0x1D, 38, (98, 149), (150,)),
        _Breakable(0x1F, 33, (99, 151, 361), (152, 362)),
        _Breakable(0x06, 41, (115,), (114,), "cart A", (1.617, -4.36, -6.513, -0.008, -0.158, -0.029)),
        _Breakable(0x04, 21, (113,), (112,), "cart B", (15.418, -4.937, 1.907, 0.0, 3.116, -0.065)),
        _Breakable(0x08, 22, (373,), (372,), "umbrella cart", (21.234, -5.4, 1.614, -0.022, 3.217, 0.001)),
        _Breakable(0x23, 40, (324, 363), (364,), "barrels"),
        _Breakable(0x2A, 46, (376,), (), "baskets", (-22.22, -2.787, 7.482, 0.0, 0.0, 0.0)),
    ),
    "MK2": (
        _Breakable(0x0D, 22, (6,), (5,), "beach cart", (5.159, -16.481, -23.819, 0.017, -3.004, -0.002)),
    ),
}
# The event of doa4_stage_sounds that plays when it breaks (0x8263d440), and where, if not at its own place.
_BREAK_SOUNDS: Dict[str, Dict[int, Tuple[object, ...]]] = {
    "MK": {
        0x11: ("stall_apple", 4.859, -4.132, 0.93), 0x14: ("stall_apple", 10.366, -4.099, 0.766),
        0x02: ("stall_apple", 10.852, -4.406, -6.402), 0x17: ("stall_apple", -6.741, -3.806, -2.872),
        0x16: ("stall_apple", -10.209, -3.646, -1.041), 0x01: ("stall_cheese", 4.888, -4.159, -6.176),
        0x1B: ("stall_cheese", -4.759, -3.652, 3.483), 0x1D: ("stall_fish", -14.052, -3.386, 0.171),
        0x1F: ("stall_wood", -8.639, -3.552, 5.064), 0x06: ("cart",), 0x04: ("cart",), 0x08: ("cart",),
        0x23: ("barrel", 18.72, -4.37, 3.02), 0x2A: ("basket",)},
    "MK2": {0x0D: ("cart",)},
}
_BREAKABLE_MODELS, _SHARD_MODELS = -400, -1000  # movers[_BREAKABLE_MODELS - 2 * i - broken], movers[_SHARD_MODELS - object]


class _Shard(NamedTuple):
    """A piece of debris (CustomPropShard): where it starts, turned how, and how fast it may fly."""
    obj: int
    at: Tuple[float, ...]  # its matrix
    launch: Tuple[float, ...]
    spread: Tuple[float, ...]
    vary: float
    bounce: float
    flags: int             # 1: it may stay on its cart, 2: it breaks where it lands
    parent: int = 0        # 1 + the shard it is a part of


def _burst(rows, at: Tuple[float, ...], mass: float, parent: int = 0) -> List[_Shard]:
    """The parts of a crate: they fly from its middle, the farther out the faster (0x825332f8)."""
    shards = []
    for part in rows:
        place = _mat4_mul(_euler_xyz_mat4(*part[4:7], *part[1:4]), at)
        way = [place[12 + k] - at[12 + k] for k in range(3)]
        far = math.hypot(*way) or 1.0
        speed = min(4.0 * far, 0.25) * mass / (part.mass * len(rows))
        shards.append(_Shard(part.obj, place, tuple(v / far * speed for v in way), (0.0,) * 3, 0.5 if 4.0 * far < 0.25 else 0.2,
                             part.bounce, 0, parent))
    return shards


def _breakable_shards(item: _Breakable) -> List[_Shard]:
    """What flies from it. A bottle is followed by its parts."""
    goods = doa4_market_goods
    place = _euler_xyz_mat4(*item.place[3:], *item.place[:3])
    if item.load == "baskets":
        return [_Shard(376, _mat4_mul(_euler_xyz_mat4(0.0, 0.0, 0.0, *at), place), (0.0,) * 3, (0.08,) * 3, 0.0, 0.5, 0) for at in _BASKETS]
    if not item.load:
        return [shard for crate in goods.CRATES[item.wall]
                for shard in _burst(goods.PARTS[crate.kind], _euler_xyz_mat4(*crate[4:7], *crate[1:4]), crate.mass)]
    shards: List[_Shard] = []
    for part in goods.PARTS[item.load]:
        at = _mat4_mul(_euler_xyz_mat4(*part[4:7], *part[1:4]), place)
        k = 0.04 / part.mass
        if item.load != "barrels":  # 0x8262a210, along the cart
            launch, spread, flags = _mat4_mul(_euler_xyz_mat4(0.0, 0.0, 0.0, 0.0, 0.1875 * k, 0.25 * k), (*place[:12], 0.0, 0.0, 0.0, 1.0))[12:15], (
                0.5 * k, 0.125 * k, 0.1 * k), 1
        elif part.obj == 118:       # 0x82533510
            launch, spread, flags = (0.0,) * 3, (0.5 * k,) * 3, 0
        else:                       # 0x8262d0e8
            launch, spread, flags = (0.0, 0.01, -0.0375 if part.obj == 446 else 0.05), (0.025, 0.0, 0.025), 0
        breaks = goods.BREAKS.get(part.obj)
        shards.append(_Shard(part.obj, at, launch, spread, 0.0, part.bounce, flags | (2 if breaks else 0)))
        if breaks:
            shards += _burst(goods.PARTS[breaks], IDENTITY, part.mass, len(shards))
    return shards


def _quaternion(m: Sequence[float]) -> Tuple[float, float, float, float]:
    """The turn of a matrix of row vectors."""
    rows = [m[0:3], m[4:7], m[8:11]]
    w = 0.5 * math.sqrt(max(0.0, 1.0 + rows[0][0] + rows[1][1] + rows[2][2]))
    x, y, z = (0.5 * math.sqrt(max(0.0, 1.0 + 2.0 * rows[k][k] - rows[0][0] - rows[1][1] - rows[2][2])) for k in range(3))
    return (math.copysign(x, rows[1][2] - rows[2][1]), math.copysign(y, rows[2][0] - rows[0][2]),
            math.copysign(z, rows[0][1] - rows[1][0]), w)


def _shard_rows(shards: Sequence[_Shard], movers: Dict[int, List[int]], shapes_lying) -> str:
    """The shards as custom_stage_bundle.c reads them."""
    data = b""
    for shard in shards:
        # Its model lies flat; this stands it up as it was.
        at = _mat4_mul(shapes_lying[shard.obj], shard.at)
        turn = _quaternion(at)
        data += struct.pack("<18h", movers[_SHARD_MODELS - shard.obj][0], *(round(v * 1024) for v in at[12:15]),
                            *(round(max(-1.0, min(1.0, v)) * 32767) for v in turn), *(round(v * 65536) for v in shard.launch),
                            *(round(v * 65536) for v in shard.spread), round(shard.vary * 1000), round(shard.bounce * 1000),
                            shard.flags, shard.parent)
    return base64.b64encode(data).decode("ascii")


def _breakable_objects(code: str) -> set:
    return {obj for item in BREAKABLES.get(code, ())
            for obj in (*item.whole, *item.broken, *(shard.obj for shard in _breakable_shards(item)))}


# Seagulls (0x82bbf0e0): the first of their 39 frames, one an update, and their flocks (0x82632050): how many, the centre
# (x, z), the stretch along z, the ellipses' radii, the heights and the speed (custom_stage_actors.h).
_STREET_GULLS = (50, (100.0, -110.0), -1.455, (50, 95), (15, 65), 34)
GULLS = {"MK": (224, (_STREET_GULLS, (50, (-110.5, -270.0), -1.405, (75, 100), (10, 55), 24))),
         "MK2": (53, (_STREET_GULLS, (50, (208.5, 73.5), -1.405, (75, 100), (20, 65), 27),
                      (50, (-110.5, -270.0), -1.405, (75, 100), (10, 55), 24)))}
_GULL_FRAMES = (0, 11, 22, 33, *range(34, 39), *range(1, 11), *range(12, 22), *range(23, 33))
_GULL_MODELS = -700  # movers[_GULL_MODELS - i]: a frame
# The beach's ripples (object 1, textures 1 to 15), what a splash is made of (object 0: foam, mist, streaks and droplets,
# 0x8264ee08) and the height of the water. shortcut: no code of DOA4 was found that draws the ripples around a fighter; drop
# them if they turn out to be for something else.
SPLASHES = {"MK2": (1, range(1, 16), 0, (16, 17, 18, 0), -17.5)}
_RING_MODELS, _DROP_MODELS = -800, -850
# Where steps sound wet: x, the z where the floor of S*_DAT.BIN turns into wet sand (material 7), the z of the shoreline
# (0x82bbee00), by which 0x82645898 tells whether a wave is there.
SHORES = {"MK2": ((-20, -38.75, -37.0), (-17, -29.5, -35.6), (-14, -21.5, -34.86), (-8, -23.0, -35.4), (-2, -24.0, -36.31),
                  (4, -23.75, -36.2), (16, -23.25, -35.76), (25, -23.0, -35.33), (31, -23.0, -34.33), (37, -22.5, -32.21),
                  (41, -22.5, -30.1), (45, -22.25, -28.0))}


_TS2_BANNERS = (
    (-1.8, -8.3, 0.0, 157), (1.8, -8.3, 0.0, 165),
    (-1.8, -6.5, 45.0, 170), (1.8, -6.5, -45.0, 175),
    (-2.4, -4.9, 90.0, 180), (2.4, -4.9, -90.0, 185),
    (-3.4, -2.9, 90.0, 190), (3.4, -2.9, -90.0, 195),
)
_TS2_CHANDELIERS = ((-4.0, 9.2303, 1.0), (0.0, 9.2303, 1.0), (4.0, 9.2303, 1.0), (-1.8, 9.2303, -3.5), (1.8, 9.2303, -3.5))
_TS2_CANDLES = ((-2.2876, 1.7899, -7.3005), (-1.7326, 1.6399, -7.4103), (1.7326, 1.6399, -7.4103), (2.2876, 1.7899, -7.3005))
_TS2_PLUMES = (
    # DOA4 0x82f3c680 (smoke[0..6]; smoke[7] is zero-positioned in DOA4): (pos, scale, period=round(40/speed)).
    ((-0.73, 2.90, -8.70), (0.7, 0.5, 0.6667), 267),
    ((-0.50, 3.00, -8.60), (0.4, 0.4, 0.6667), 229),
    ((-0.45, 2.80, -8.60), (0.8, 0.5, 0.6667), 400),
    ((0.62, 2.90, -8.67), (0.3, 0.4, 0.6667), 160),
    ((0.78, 2.90, -8.80), (0.5, 0.5, 0.6667), 267),
    ((0.53, 3.00, -8.60), (0.5, 0.5, 0.6667), 229),
    ((0.50, 2.85, -8.60), (0.7, 0.5, 0.6667), 400),
)
_TS2_BELLS = (
    # DOA4 0x82f34f20: (base_pos, yaw_deg, trigger_pos).
    ((-6.3969, 0.0, 1.8101), -70.0, (-5.8, 0.0, 1.6)),
    ((6.3550, 0.0, 2.0150), 70.0, (5.8, 0.0, 1.8)),
)
_TS2_BELL_FRAME = (
    (128, (-0.0123, 0.12, 0.0239)),
    (114, (0.0, 2.4413, 0.0277)),
    (129, (1.2743, 1.9766, 0.0282)),
    (130, (-1.2708, 1.9766, 0.0282)),
)
_TS2_BALCONY_PANELS = (
    (210, (-1.7647, 11.1835, 4.3344)),
    (211, (-0.4943, 11.1835, 4.3344)),
    (212, (0.7761, 11.1835, 4.3344)),
    (213, (2.0465, 11.1835, 4.3344)),
)
_TS2_PIVOT_SHIFT_Y: Dict[int, float] = {
    60: -4.4860, 132: -4.9803, 133: -5.0360,
    159: -0.7209, 160: -2.6919,
    **{obj: -3.3782 for _, _, _, obj in _TS2_BANNERS},
    126: -1.0875, 127: -1.0875,
}
_TS2_MOVING = (
    set(range(16, 56))
    | {60, 114, 124, 126, 127, 128, 129, 130, 131, 132, 133}
    | {158, 159, 160}
    | {obj for _, _, _, obj in _TS2_BANNERS}
    | {205, 208, 209, 210, 211, 212, 213}
)


# Dojo (NY): DOA4 scripted loose objects, planar mirror room (obj 82), lanterns, blinds/tassels, shoji, corridor lamps/flames.
_NY_SHOJI_PIVOT = {obj: (x, 0.02, z) for _, screens in _NY_SCREENS for obj, x, z in screens}  # the bottom edge
_NY_LANTERNS = (
    # DOA4 0x834c7570 (obj 194): 6 arena + 5 corridor/porch ceiling lanterns.
    (1.5025, 4.12, 0.4951), (1.5025, 4.12, -2.5357), (5.686, 4.12, -2.4662),
    (5.686, 4.12, 0.529), (-2.6706, 4.12, 0.4901), (-2.6706, 4.12, -2.497),
    (1.5025, 4.12, -5.7187), (1.5025, 4.12, 3.7529), (1.5025, 4.12, 6.8864),
    (1.5025, 4.12, 10.1084), (1.5025, 4.12, 13.2927),
)
_NY_GLOWS = (
    # DOA4 0x834c7810 (obj 192): 11 inside ceiling lanterns + 9 on porch/corridor.
    (1.5072, 2.9792, 0.4905), (1.5072, 2.9792, -2.5403), (5.6907, 2.9792, -2.4709),
    (5.6907, 2.9792, 0.5244), (-2.6659, 2.9792, 0.4856), (-2.6659, 2.9792, -2.5017),
    (1.5072, 2.9792, -5.7233), (1.5072, 2.9792, 3.7483), (1.5072, 2.9792, 6.8818),
    (1.5072, 2.9792, 10.1038), (1.5072, 2.9792, 13.2881),
    (-0.9232, 3.1141, -13.1703), (2.0018, 3.1141, -13.1703), (4.9268, 3.1141, -13.1703),
    (6.7854, 3.1027, 10.1047), (6.7854, 3.1027, 6.9012), (6.7854, 3.1027, 3.7064),
    (-3.0255, 2.0569, 20.0343), (-0.1005, 2.0569, 20.0343), (2.8245, 2.0569, 20.0343),
)
_NY_BLINDS = (
    # DOA4 0x834bce70 / 0x82bbd8f0..0x82bbd9d8: (blind_obj, tassel0, tassel1, pos, yaw_deg).
    (109, 110, 111, (4.6025, 2.4221, -3.975), -90.0),
    (112, 113, 114, (4.6025, 2.4221, -1.975), -90.0),
    (115, 116, 117, (4.6025, 2.4221, 0.025), -90.0),
    (119, 120, 121, (0.475, 3.175, -4.0975), 180.0),
    (122, 123, 124, (2.475, 3.175, -4.0975), 180.0),
    (125, 126, 127, (4.475, 3.175, -4.0975), 180.0),
    (128, 129, 130, (-1.6025, 2.425, -2.025), 90.0),
    (131, 132, 133, (-1.6025, 2.425, -0.025), 90.0),
    (134, 135, 136, (-1.6025, 2.425, 1.975), 90.0),
)
_NY_BLIND_BEAMS = (224, 222, 223)  # the beam of each three
_NY_FLAMES_LAMP = (
    # DOA4 0x834c71f0..0x834c72b0: 5 corridor hanging lamp flames (obj 184..188 chains + 189 shade + 190 flame).
    (-3.1967, 1.9578, 8.4984), (-3.1727, 1.9578, 11.7068), (-3.1967, 1.9578, 14.8997),
    (-1.5994, 1.9578, 16.4918), (1.5017, 1.9578, 16.5074),
)
_NY_FLAMES_MIRRORED = (
    # DOA4 0x834c72e0..0x834c7310: 2 corridor candle flames also drawn in the mirror pass (0x82655368).
    (4.8902, 1.0934, 13.7866), (4.8891, 1.1350, 12.8062),
)
# 16 evenly-sampled frames from DOA4 0x82bbdef0's 33-texture candle flame cycle (248..281).
_NY_FLAME_TEXS = (248, 250, 252, 254, 256, 258, 260, 262, 264, 266, 268, 270, 272, 274, 278, 280)
_NY_MOVING = (
    {0, 1, 82, 183, 184, 185, 186, 187, 188, 189, 190, 192, 194}
    | set(_NY_SHOJI_PIVOT)
    | {obj for b, t0, t1, *_ in _NY_BLINDS for obj in (b, t0, t1)}
)


# What DOA4 draws while the fight is on the veranda (0x82bbd1e8, 0x82bbd174, 0x82bbd3c4), without the room's lamps,
# blinds and screens.
_NY_OUTSIDE = _ids(
    "2-11,46,58-63,67-70,72,74-77,83,106-108,118,138-148,150-152,154-182,196-199,201-203,205-210,216-217,"
    "225-231,238,240,242-245,247,249-250,252,254-255,257,259-267,269-271,273,275,277,279,286-287")
# The objects that hide with each of the Dojo's own fade volumes (0x82bbd6b8). Those of the screens (1-8, 12-16) go
# with _NY_SCREENS, that of the revolving wall (0) with nothing.
_NY_FADES = {volume: _ids(objects) for volume, objects in {
    9: "63", 10: "64", 11: "65", 17: "146", 18: "147", 19: "58,61,67,143,156,175,196,228,230-231", 20: "172,243",
    21: "59,62,83,144,161,171,176,216,226", 22: "173,244", 23: "148,150-151,164", 24: "152,154-155,165",
    25: "141,157,160,168,178-179", 26: "107,142,158-159,169,177,180", 27: "183", 39: "55,78,211", 40: "79,212", 41: "80,213",
    42: "81,214", 43: "218", 44: "219", 45: "57,220", 46: "56,221", 47: "222", 48: "223", 49: "224", 50: "108,225",
    51: "200,246", 52: "247", 53: "60,248", 54: "75,207,233-234,290-291", 55: "76,198,208,232,235-236",
    56: "46,118,197,240-241,250,273", 57: "68,201,261", 58: "69,202,262", 59: "70,203,263,277",
    60: "204,251,254,264,271,274,278", 61: "72,199,205-206,242,255,260,265,272,275", 62: "215,239,253,256,276", 63: "217,259",
    64: "292", 65: "293", 66: "294"}.items()}
_NY_REFLECTED = -500  # movers[_NY_REFLECTED - obj]: a copy for the pond's mirror image
_NY_FADE_FLOOR = 0.2  # 0x82177bcc: these never hide whole (0x82bbdc48)
_NY_FADES_IN_PART = set(range(1, 17)) | {23, 24} | set(range(39, 51))
# The revolving wall: 0x82ebcf20, drawn by its object 0 inside and 1 outside (0x8265c940). Its turn is 0x82bbe2f0, in
# degrees at each update: half a turn in a second, quick at first.
_NY_DOOR = (2.0, 1.495, -8.0)
# shortcut: the camera's height there, chosen to clear the beam that hangs before the garden (2.9).
_NY_VERANDA_CEILING = 2.6
# The fighters' light there (0x82bbd500, set by 0x826512b0): moonlight from the garden.
_NY_VERANDA_AMBIENT = (0.335, 0.335, 0.335)
_NY_VERANDA_LIGHTS = (_sun(0, 0x8C00, (0.71, 0.71, 0.91)), _sun(0x0400, 0x5000, (0.47, 0.42, 0.3)),
                      _sun(0x0200, 0xD000, (0.65, 0.42, 0.33)), _sun(0xFC00, 0x0C00, (0.64, 0.58, 0.45)))
_NY_DOOR_TURN = (
    0, 20.5, 29, 35.6, 41.1, 45.9, 50.4, 54.4, 58.2, 61.8, 65.2, 68.5, 71.7, 74.8, 77.8, 80.7, 83.6, 86.6, 89.7, 93,
    96, 98.6, 101, 103.3, 105.6, 107.8, 110.1, 112.3, 114.5, 116.7, 118.9, 121.2, 123.4, 125.7, 127.9, 130.2, 132.5,
    134.9, 137.2, 139.6, 142, 144.5, 147, 149.6, 152.2, 154.9, 157.7, 160.6, 163.5, 166.7, 170, 173.5, 177.5, 182,
    180.4, 178.6, 177, 178, 179.1, 180,
)


def _stage_moving_objects(code: str) -> set:
    moving = CAR_OBJECTS.get(code, set()).union(*(book[1] for book in FLIPBOOKS.get(code, ())))
    moving |= set(RAIN_OBJECTS.get(code, ()))
    if code in PROJECTORS:
        moving.add(PROJECTORS[code]["object"])
    if code in SEAS and code != "NY":  # there the scene shows them too
        moving |= set(SEAS[code].mirrored)
    if code == "AQU":
        moving |= {1, 2}
    elif code == "TS2":
        moving |= _TS2_MOVING
    elif code == "NY":
        moving |= _NY_MOVING
    elif code == "RAY":
        moving |= _RAY_BURST
    elif code == "MK":
        moving |= _PENNANT_OBJECTS
    return moving | _ingredients(code)


def _ingredients(code: str) -> set:
    """The objects of Seaside Market that only go into models put together from several."""
    first = GULLS[code][0] if code in GULLS else 0
    return (_fade_group_objects(code) | _breakable_objects(code) | _loose_objects(code) | {first + i for i in _GULL_FRAMES if first}
            | {SPLASHES[code][i] for i in (0, 2) if code in SPLASHES}
            | {obj for flags in FLAGS.get(code, ()) for obj in flags.objects})


def _rot_y_vec(x: float, y: float, z: float, yaw_deg: float) -> Tuple[float, float, float]:
    r = math.radians(yaw_deg)
    c, s = math.cos(r), math.sin(r)
    return (x * c + z * s, y, -x * s + z * c)


def _ts2_scripts(movers: Dict[int, List[int]], shapes, pieces, outline) -> Tuple[List[Dict[str, object]], List[Dict[str, object]], List[Dict[str, object]]]:
    """DOA4 TS2 loose props, smoke plumes, candles, chandeliers, banners, and reactive side bells."""
    extra_models: List[Dict[str, object]] = []
    books: List[Dict[str, object]] = []
    props: List[Dict[str, object]] = []

    # Static candle wax bodies (obj 205), intact upper balcony panels (210..213), and extra obj 125 copies.
    for pos in _TS2_CANDLES:
        for m in movers.get(205, ()):
            extra_models.append({"model_index": m, "pos": list(pos)})
    for obj, pos in _TS2_BALCONY_PANELS:
        for m in movers.get(obj, ()):
            extra_models.append({"model_index": m, "pos": list(pos), "rot": [0.0, 180.0, 0.0]})
    for pos, yaw in (((3.6, 9.85, -1.15), 24.0), ((-3.5, 9.85, -1.15), -24.0)):
        for m in movers.get(125, ()):
            extra_models.append({"model_index": m, "pos": list(pos), "rot": [0.0, yaw, 0.0], "scale": [1.02, 1.21, 1.0]})

    # 7 altar smoke plumes (obj 16..55, 40 frames), grouped by period.
    plume_objs = list(range(16, 56))
    if all(obj in movers for obj in plume_objs):
        by_period: Dict[int, List[Dict[str, object]]] = {}
        for i, (pos, scale, period) in enumerate(_TS2_PLUMES):
            by_period.setdefault(period, []).append({"pos": list(pos), "scale": list(scale), "phase": (i * 37) % period})
        for frames in zip(*(movers[obj] for obj in plume_objs)):
            for period, instances in by_period.items():
                books.append({"frames": list(frames), "period": period, "instances": instances})

    # 4 flickering altar candle flames (obj 208) and additive halos (obj 209).
    for obj, dy, wobble, wp in (
        (208, 0.4248, [2.5, 8.0, 5.0], [37, 53, 41]),
        (209, 0.5431, [0.0, 0.0, 4.0], [0, 0, 47]),
    ):
        for m in movers.get(obj, ()):
            books.append({
                "frames": [m], "period": 1, "wobble": wobble, "wobble_period": wp,
                "instances": [{"pos": [x, round(y + dy, 4), z], "phase": i * 19} for i, (x, y, z) in enumerate(_TS2_CANDLES)],
            })

    # 5 swinging chandeliers (obj 131 chain, 60 body, 132 finial, 133 glow) pivoted at y=9.2303.
    # shortcut: DOA4's pendulum impulse constants are approximated with a gentle ambient sway.
    for obj in (131, 60, 132, 133):
        for m in movers.get(obj, ()):
            books.append({
                "frames": [m], "period": 1, "wobble": [1.6, 0.0, 1.4], "wobble_period": [210, 0, 260],
                "instances": [{"pos": list(pos), "phase": i * 47} for i, pos in enumerate(_TS2_CHANDELIERS)],
            })

    # 8 hanging temple banners (shared 158, 159, 160 + unique panels) pivoted at y=9.2209.
    banner_wobble = {"wobble": [2.2, 0.0, 0.8], "wobble_period": [190, 0, 250], "rot_order": "xyz"}
    for obj in (158, 159, 160):
        for m in movers.get(obj, ()):
            books.append({
                "frames": [m], "period": 1, **banner_wobble,
                "instances": [{"pos": [x, 9.2209, z], "rot": [0.0, yaw, 0.0], "phase": i * 31}
                              for i, (x, z, yaw, _) in enumerate(_TS2_BANNERS)],
            })
    for i, (x, z, yaw, obj) in enumerate(_TS2_BANNERS):
        for m in movers.get(obj, ()):
            books.append({
                "frames": [m], "period": 1, **banner_wobble,
                "instances": [{"pos": [x, 9.2209, z], "rot": [0.0, yaw, 0.0], "phase": i * 31}],
            })

    # The bells stand inside the arena's edge, so each hides by its own panel and not with the wall behind it.
    # A piece is known by a model: each bell takes one of its frame's.
    bell_fade = [m for obj in (128, 114) for m in movers.get(obj, ())[:1]]
    for m, ((bx, by, bz), yaw, _) in zip(bell_fade, _TS2_BELLS):
        dx, _, dz = _rot_y_vec(1.5, 0.0, 0.0, yaw)
        pieces.append({"model_index": m, "sphere": [bx, by + 1.0, bz, 2.5],
                       "vertices": [(bx + k * dx, by + y, bz + k * dz) for k in (-1, 1) for y in (-1.0, 3.0)],
                       "triangles": [(0, 1, 2), (1, 3, 2)]})

    # 2 side bells: static frames (128, 114, 129, 130) with wall fade, plus reactive swinging gongs (124, 126, 127).
    for obj, (lx, ly, lz) in _TS2_BELL_FRAME:
        for m in movers.get(obj, ()):
            instances = []
            for bi, ((bx, by, bz), yaw, _) in enumerate(_TS2_BELLS):
                rx, ry, rz = _rot_y_vec(lx, ly, lz, yaw)
                inst: Dict[str, object] = {"pos": [round(bx + rx, 4), round(by + ry, 4), round(bz + rz, 4)], "rot": [0.0, yaw, 0.0]}
                if bi < len(bell_fade):
                    inst["fade_model"] = bell_fade[bi]
                instances.append(inst)
            books.append({"frames": [m], "period": 1, "instances": instances})

    gong_models = [m for obj in (124, 126, 127) for m in movers.get(obj, ())]
    if gong_models:
        for bi, ((bx, by, bz), yaw, trig) in enumerate(_TS2_BELLS):
            rx, ry, rz = _rot_y_vec(0.0, 2.2734, 0.0242, yaw)
            pivot = [round(bx + rx, 4), round(by + ry, 4), round(bz + rz, 4)]
            for start in range(0, len(gong_models), 4):
                prop: Dict[str, object] = {
                    "kind": "swing", "axis": "x", "models": gong_models[start : start + 4],
                    "pos": pivot, "rot": [0.0, yaw, 0.0], "rot_order": "xyz",
                    "trigger_pos": list(trig), "trigger_radius": 1.8,
                    "ambient_amp": 1.5, "ambient_period": 240, "phase": bi * 120,
                    # shortcut: DOA4 bell spring/damping (0x82f34e10..4e40) mapped to single-axis pendulum.
                    "impulse": 6.0, "stiffness": 0.03, "damping": 0.985, "max_angle": 30.0,
                }
                if bi < len(bell_fade):
                    prop["fade_model"] = bell_fade[bi]
                props.append(prop)

    return extra_models, books, props


def _ny_scripts(movers: Dict[int, List[int]], pieces, outline, beams: Sequence[int] = ()) -> Tuple[List[Dict[str, object]], List[Dict[str, object]], List[Dict[str, object]]]:
    """DOA4 NY mirror room, hanging lanterns/glows, bamboo blinds/tassels, breakable shoji, and corridor lamps/flames."""
    extra_models: List[Dict[str, object]] = []
    books: List[Dict[str, object]] = []
    props: List[Dict[str, object]] = []

    # The painted screen on the porch (obj 183 at 0x82ebcef0, turned -1.3788 rad), along DOA4's wall 0x27.
    for m in movers.get(183, ()):
        extra_models.append({"model_index": m, "pos": [3.9727, 0.1, -5.6084], "rot": [0.0, -79.0, 0.0]})
    for obj in (0, 1):
        for start in range(0, len(movers.get(obj, ())), 4):
            props.append({"kind": "door", "axis": "y", "models": movers[obj][start : start + 4], "pos": list(_NY_DOOR),
                          "turn": list(_NY_DOOR_TURN)})
    for prop in props[:1]:  # one wall, one sound
        prop.update(sound="revolving_wall", sound_pos=list(_NY_DOOR))

    # Mirror-only indoor room copy (obj 82, 0x82653d38): enables custom_stage_screen.c's floor mirror pass.
    for m in movers.get(82, ()):
        books.append({"frames": [m], "period": 1, "scene": False, "instances": [{"pos": [0.0, 0.0, 0.0]}]})

    for obj in SEAS["NY"].mirrored:
        for m in movers.get(_NY_REFLECTED - obj, ()):
            books.append({"frames": [m], "period": 1, "scene": False, "instances": [{"pos": [0.0, 0.0, 0.0]}]})

    # 11 hanging ceiling lanterns (obj 194) and 20 additive lantern glow sprites (obj 192).
    for m in movers.get(194, ()):
        books.append({
            "frames": [m], "period": 1, "wobble": [1.2, 0.0, 1.2], "wobble_period": [210, 0, 250],
            "instances": [{"pos": list(pos), "phase": i * 29} for i, pos in enumerate(_NY_LANTERNS)],
        })
    for m in movers.get(192, ()):
        books.append({
            "frames": [m], "period": 1, "wobble": [0.0, 0.0, 3.0], "wobble_period": [0, 0, 47],
            "instances": [{"pos": list(pos), "phase": i * 17} for i, pos in enumerate(_NY_GLOWS)],
        })

    # 9 bamboo blinds and 18 hanging tassels (tassel cloth attachment points from 0x834c76d0: x=0.475 and 1.4625, y=-0.51).
    for bi, (blind, t0, t1, (bx, by, bz), yaw) in enumerate(_NY_BLINDS):
        beam = {"fade_model": beams[bi // 3]} if beams else {}  # a blind hides with the beam it hangs from
        for m in movers.get(blind, ()):
            inst: Dict[str, object] = {"pos": [bx, by, bz], "rot": [0.0, yaw, 0.0], "phase": bi * 23, **beam}
            books.append({"frames": [m], "period": 1, "rot_order": "xyz",
                          "wobble": [1.8, 0.0, 0.0], "wobble_period": [210, 0, 0], "instances": [inst]})
        for ti, (tobj, lx) in enumerate(((t0, 0.475), (t1, 1.4625))):
            rx, ry, rz = _rot_y_vec(lx, -0.51, 0.0, yaw)
            for m in movers.get(tobj, ()):
                inst = {"pos": [round(bx + rx, 4), round(by + ry, 4), round(bz + rz, 4)],
                        "rot": [0.0, yaw, 0.0], "phase": bi * 23 + ti * 13, **beam}
                books.append({"frames": [m], "period": 1, "rot_order": "xyz",
                              "wobble": [4.0, 0.0, 2.5], "wobble_period": [160, 0, 195], "instances": [inst]})

    # 5 corridor hanging lamps: chains (obj 184..188) and lamp shade (obj 189).
    for i, (fx, fy, fz) in enumerate(_NY_FLAMES_LAMP):
        for m in movers.get(184 + i, ()):
            books.append({"frames": [m], "period": 1, "mirror": False,
                          "wobble": [1.5, 0.0, 1.5], "wobble_period": [200, 0, 240],
                          "instances": [{"pos": [fx, round(fy + 0.72, 4), fz], "phase": i * 31}]})
    for m in movers.get(189, ()):
        books.append({"frames": [m], "period": 1, "mirror": False,
                      "wobble": [1.5, 0.0, 1.5], "wobble_period": [200, 0, 240],
                      "instances": [{"pos": [fx, round(fy + 0.16, 4), fz], "phase": i * 31}
                                    for i, (fx, fy, fz) in enumerate(_NY_FLAMES_LAMP)]})

    # 7 animated corridor candle/lamp flames (16-frame cycle from DOA4 0x82bbdef0).
    flame_keys = [-100 - fi for fi in range(len(_NY_FLAME_TEXS))]
    if all(k in movers for k in flame_keys):
        for frames in zip(*(movers[k] for k in flame_keys)):
            books.append({"frames": list(frames), "period": 48, "mirror": False,
                          "instances": [{"pos": list(pos), "phase": (i * 7) % 48} for i, pos in enumerate(_NY_FLAMES_LAMP)]})
            books.append({"frames": list(frames), "period": 48,
                          "instances": [{"pos": list(pos), "phase": (i * 11) % 48} for i, pos in enumerate(_NY_FLAMES_MIRRORED)]})

    # 24 breakable screens. Each wall of them is a box in the collision that opens when they fall. Until then
    # it hides while it is between the camera and a fighter.
    first_wall = len(outline)
    for n, (axis, screens) in enumerate(_NY_SCREENS):
        screens = [screen for screen in screens if movers.get(screen[0])]
        if not screens:
            continue
        fade_model = movers[screens[0][0]][0]
        x0, z0, x1, z1, wall_type = COLLISION_BOXES["NY"][n]
        ends = [(x0, (z0 + z1) / 2), (x1, (z0 + z1) / 2)] if axis == "x" else [((x0 + x1) / 2, z0), ((x0 + x1) / 2, z1)]
        pieces.append({"model_index": fade_model, "sphere": [(x0 + x1) / 2, 0.7, (z0 + z1) / 2, 2.5],
                       "vertices": [(x, y, z) for x, z in ends for y in (-1.0, 2.4)],
                       "triangles": [(0, 1, 2), (1, 3, 2)]})
        for layer, (obj, x, z) in enumerate(screens):
            slide_y = 0.06 * layer  # one lies on the other
            props.append({
                "kind": "break", "axis": axis, "models": movers[obj][:4], "pos": list(_NY_SHOJI_PIVOT[obj]),
                "trigger_pos": [x, 0.0, z], "trigger_radius": 0.9, "trigger_half": _NY_SCREEN_HALF,
                "walls": [first_wall + 4 * n, 4, wall_type, first_wall + 4 * len(COLLISION_BOXES["NY"])], "fade_model": fade_model,
                # shortcut: DOA4 shoji topple physics (0x8265f1a8) mapped to single-axis fall + slide.
                "fall_angle": 88.0, "fall_accel": 0.7,
                "fall_slide": [0.0, slide_y, 0.55] if axis == "x" else [-0.55, slide_y, 0.0],
                "fall_drop": 0.0 if axis == "x" else 0.1,  # into the gallery
            })

    return extra_models, books, props


def _car_lane(lane: int, x: float, forward: bool) -> List[Dict[str, object]]:
    """In from the side street, 250 m along the lane, and out by the next street."""
    side, way = 1 if x > 0 else -1, 1 if forward else -1
    outer = abs(x) > 4
    y = 0.34 if outer else 0.38  # the tires reach 0.29 under a car's origin, and the road is cambered
    begin, end = (-150.0, 100.0) if forward else (100.0, -150.0)
    # Cars turn in and out on their own side of the road.
    enter, turn = side * (15.0 if outer else 12.5), -side * (10.0 if outer else 20.0)
    leave_x, leave_z = x + side * 20.0, 125.0 if forward else -170.0
    return [
        {"frames": 50, "from": (enter, y, begin - 15.0 * way), "from_tangent": (turn, 0.0, 0.0),
         "to": (x, y, begin), "to_tangent": (0.0, 0.0, 20.0 * way)},
        # A car may leave its lane 50 m or less from the middle of the street (0x825a6030), for the one beside it.
        {"frames": 625, "from": (x, y, begin), "to": (x, y, end), "swerve": (*((250, 500) if forward else (125, 375)), lane ^ 1)},
        {"frames": 120, "from": (x, y, end), "from_tangent": (0.0, 0.0, 20.0 * way),
         "to": (leave_x, y, leave_z), "to_tangent": (side * 20.0, 0.0, 0.0)},
    ]


def _traffic(models: Dict[int, List[int]], origin) -> Dict[str, object]:
    """The Casino's cars (DOA4's 0x825a9c18): four of each kind, on four lanes."""
    lanes = [_car_lane(i, x, forward) for i, (x, forward) in enumerate(((-6.0, True), (-2.25, True), (2.25, False), (6.0, False)))]
    for lane in lanes:
        for part in lane:
            for end in ("from", "to"):
                part[end] = tuple(round(a - b, 4) for a, b in zip(part[end], origin))
    return {
        "interval": 150, "chances": [50, 50, 100, 100, 150, 200],
        "vehicles": [{"models": [i for obj in car for i in models[obj]], "count": 4, "wheel_models": models[CAR_WHEEL],
                      "wheels": [(x, 0.01, z) for x in (0.6354, -0.6354) for z in (0.1126, -2.6074)], "wheel_spin": 60.0,
                      # DOA4's box (0x825a81f0) and damage (0x824eb778); a full life is 240 in both games. The box is
                      # about the front axle, where the car's origin is, so it hits 2 m before the bumper.
                      "hit_low": (-1.0, -1.0, -3.0), "hit_high": (1.0, 1.2, 3.0), "hit_direct": 0.75, "hit_damage": 30,
                      "body_low": (-1.0, -1.0, -3.83), "body_high": (1.0, 1.2, 1.3), "siren": car[0] == 0x158}
                     for car in CARS],
        "lanes": lanes,
        # 0x825a7950 and the ways at 0x82bcebb0: 30 m on, in the other lane, in 104 updates.
        # shortcut: DOA4's lanes meet at x -4 and 4, here half way between them.
        "swerve": {"ahead": 30.0, "aside": 2.0, "every": 5, "frames": 104, "advance": 75},
    }


def _rain(models: Dict[int, List[int]], origin) -> Dict[str, object]:
    """The Casino's falling rain and mist curtains (DOA4 0x82bd1048, 0x82a435b8..0x82a43ef0, 0x825b9508, 0x825b9b00)."""
    cyl, sheet = models[0x151][0], models[0x152][0]

    def shift(p):
        return [round(a - b, 4) for a, b in zip(p, origin)]

    zs = (-55.0, -45.0, -35.0, -25.0, -15.0, -5.0, 5.0, 15.0, 25.0, 35.0, 45.0, 55.0)
    lanes = [{
        "cylinder_model": cyl, "sheet_model": sheet,
        "cylinder_graze": [0.9, 0.95], "sheet_graze": [0.4, 0.6], "sheet_yaw": 90.0,
        "stations": [shift((x, 2.6, z)) for z in zs],
    } for x in (4.8, -4.2)]
    upper = ((0.0, 7.6, 30.0), (4.8, 7.6, 10.0), (-4.2, 7.6, 10.0),
             (4.8, 7.6, -10.0), (-4.2, 7.6, -10.0), (0.0, 7.6, -30.0))
    fixed_sheets = ((-20.0, 2.6, -22.0), (-21.0, 2.6, -8.0), (-21.0, 2.6, 1.0), (-20.0, 2.6, 15.0),
                    (0.3, 2.6, -15.0), (0.3, 2.6, -5.0), (0.3, 2.6, 5.0), (0.5, 2.6, 15.0))
    fixed = ([{"model": cyl, "pos": shift(p), "yaw": 0.0, "distance_fade": False} for p in upper] +
             [{"model": sheet, "pos": shift(p), "yaw": 90.0, "graze": [0.0, 0.5], "distance_fade": True}
              for p in fixed_sheets])
    return {
        "near_min": 2.0, "near_max": 4.0, "far_min": 45.0, "far_max": 50.0, "fade_step": 0.2,
        "lanes": lanes, "fixed": fixed,
    }


def _flipbooks(code: str, movers: Dict[int, List[int]], shapes, pieces, origin, outline) -> List[Dict[str, object]]:
    """The signs, flames, and rotating structures of a stage. One on a wall that can hide goes with it."""
    walls, rails = {}, doa4_vault.RAILS.get(code, ())
    for piece in pieces:
        walls.setdefault(tuple(_behind(shapes[piece["model_index"]], outline, rails)), piece["model_index"])
    books = []
    for period, objects, place, *extra in FLIPBOOKS.get(code, ()):
        pos, turn = place or ((0.0, 0.0, 0.0), 0.0)
        shift = [round(a - b, 4) for a, b in zip(pos, origin)]
        spin = extra[1] if len(extra) >= 2 and extra[0] == "spin" else None
        view = extra[0] if extra and extra[0] in ("scene", "mirror") else None
        for frames in zip(*(movers[obj] for obj in objects)):
            instance: Dict[str, object] = {"pos": shift}
            points = [tuple(a + b for a, b in zip(p, shift)) for p in shapes[frames[0]]]
            wall = walls.get(tuple(_behind(points, outline, rails)))
            if not turn and not spin and wall is not None and _in_reach(points, outline):
                instance["fade_model"] = wall
            book: Dict[str, object] = {"frames": frames, "period": period, "rot": (0.0, turn, 0.0), "instances": [instance]}
            if spin:
                book["spin"] = spin
            if view:
                book["mirror" if view == "scene" else "scene"] = False
            books.append(book)
    return books


def _projectors(code: str, movers: Dict[int, List[int]]) -> Dict[str, object]:
    """Build effects.projectors from PROJECTORS[code] and its converted model index."""
    spec = PROJECTORS[code]
    models = movers[int(spec["object"])]
    return {
        "model_index": models[0],
        "origin": spec["origin"],
        "target_y": spec["target_y"],
        "dist_min": spec["dist_min"], "dist_max": spec["dist_max"], "half_size": spec["half_size"],
        "vel_min": spec["vel_min"], "vel_max": spec["vel_max"], "init_vel_max": spec["init_vel_max"],
        "step": spec["step"], "sequences": spec["sequences"], "lights": spec["lights"],
    }


def _behind(points, outline, rails=()) -> List[int]:
    """The sides of the arena that all the points are behind, or the rail inside it that they stand in, counted on from
    the sides. A lamp post on a rail goes with it."""
    low = [(x, z) for x, y, z in points if y < 1.5]
    for i, (x0, x1, z0, z1) in enumerate(rails):
        if low and all(x0 - 0.1 <= x <= x1 + 0.1 and z0 - 1 <= z <= z1 + 1 for x, z in low):
            return [len(outline) + i]
    sides = []
    for side, ((ax, az), (bx, bz)) in enumerate(zip(outline, outline[1:] + outline[:1])):
        length = math.hypot(bx - ax, bz - az)
        ux, uz = (bx - ax) / length, (bz - az) / length
        # Pillars and frames reach a little into the arena.
        if min(ux * (z - az) - uz * (x - ax) for x, _, z in points) > -0.75:
            sides.append(side)
    return sides


def _in_reach(points, outline) -> bool:
    """Whether the points come near enough to the arena to stand before the camera."""
    (x0, x1), (y0, _), (z0, z1) = ((min(axis), max(axis)) for axis in zip(*points))
    xs, zs = zip(*outline)
    return x0 < max(xs) + 5 and x1 > min(xs) - 5 and z0 < max(zs) + 5 and z1 > min(zs) - 5 and y0 < 4


def _is_floor(a, b, c) -> bool:
    """Whether a triangle lies flat at the floor's height. The top of a rail or a tub goes with its sides."""
    u, v = [q - p for p, q in zip(a, b)], [q - p for p, q in zip(a, c)]
    normal = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    return max(a[1], b[1], c[1]) < 0.3 and abs(normal[1]) > 0.7 * math.hypot(*normal)


def _only_parts(ib: bytes, parts: Sequence[_Submesh]) -> Tuple[bytes, List[_Submesh]]:
    """The indices of some of an object's parts, and those parts on them."""
    out, kept = b"", []
    for part in parts:
        kept.append(part._replace(start=len(out) // 2))
        out += ib[part.start * 2 : (part.start + part.count + 2) * 2]
    return out, kept


def _split_under_floor(candidates: List[List[object]]) -> List[List[object]]:
    """Put blended mirrored triangles below y=0 in draw-order list 1, ahead of an opacity floor.

    On stages like POL, mirrored chandelier crystals and additive glows sit below y=0 inside
    blended meshes; if they stay in list 3, the list-1 opacity floor depth-culls them.
    """
    out: List[List[object]] = []
    floors: List[List[object]] = []
    for cand in candidates:
        le_vb, le_ib, parts, bounds, binding = cand
        if any(_opacity_uv(p) is not None for p in parts):
            floors.append(cand)
            continue
        if bounds[2] >= -0.01 or not any(p.blend for p in parts):
            out.append(cand)
            continue
        stride = _VERTEX_STRIDE[binding]
        ys = [struct.unpack_from("<f", le_vb, at + 4)[0] for at in range(0, len(le_vb), stride)]
        indices = struct.unpack(f"<{len(le_ib) // 2}H", le_ib)
        new_ib = b""
        new_parts: List[_Submesh] = []
        changed = False
        for part in parts:
            if not part.blend:
                strip = le_ib[part.start * 2 : (part.start + part.count + 2) * 2]
                new_parts.append(part._replace(start=len(new_ib) // 2))
                new_ib += strip
                continue
            runs: Dict[bool, List[List[int]]] = {}
            last = None
            for i in range(part.count):
                tri = indices[part.start + i : part.start + i + 3]
                if len(set(tri)) < 3:
                    last = None
                    continue
                below = max(ys[n] for n in tri) <= 0.01
                if below == last:
                    runs[below][-1].append(tri[2])
                else:
                    runs.setdefault(below, []).append([tri[0]] * (i % 2) + list(tri))
                last = below
            if True not in runs:
                strip = le_ib[part.start * 2 : (part.start + part.count + 2) * 2]
                new_parts.append(part._replace(start=len(new_ib) // 2))
                new_ib += strip
                continue
            changed = True
            for below in (True, False):
                if below not in runs:
                    continue
                strip = _stitch_strips(runs[below])
                if len(strip) >= 6:
                    new_parts.append(part._replace(start=len(new_ib) // 2, count=len(strip) // 2 - 2, under_floor=below))
                    new_ib += strip
        out.append([le_vb, new_ib, new_parts, bounds, binding] if changed else cand)
    return out + floors


def _join(candidates) -> List[List[object]]:
    """The candidates that share a vertex layout as one each."""
    joined: List[List[object]] = []
    for vb, ib, parts, _, binding in candidates:
        stride = _VERTEX_STRIDE[binding]
        whole = next((c for c in joined if c[4] == binding and (len(c[0]) + len(vb)) // stride <= 0xFFFF), None)
        if whole is None:
            whole = [b"", b"", [], None, binding]
            joined.append(whole)
        base, first = len(whole[0]) // stride, len(whole[1]) // 2
        whole[0] += vb
        whole[1] += struct.pack(f"<{len(ib) // 2}H", *(n + base for n in struct.unpack(f"<{len(ib) // 2}H", ib)))
        whole[2] += [part._replace(start=part.start + first) for part in parts]
        whole[3] = _vb_bounds(whole[0], stride)
    return joined


def _placed_copy(cand: List[object], matrix: Tuple[float, ...]) -> List[object]:
    vb, ib, parts, _, binding = cand
    stride = _VERTEX_STRIDE[binding]
    vb = _place_vertices(vb, stride, binding != 3 and all(_opacity_uv(part) is None for part in parts), matrix)
    return [vb, ib, parts, _vb_bounds(vb, stride), binding]


def _sway_pivot(group: _FadeGroup) -> Tuple[float, ...]:
    return tuple(group.placed[0][1][12:15]) if group.sway else (0.0, 0.0, 0.0)


def _breakable_parts(item: _Breakable, objects: Tuple[int, ...], turned: Tuple[float, ...]):
    """A breakable's objects around its place, which is the origin for what is modelled where it stands."""
    if item.load != "baskets":
        return [(obj, turned) for obj in objects]
    return [(obj, _euler_xyz_mat4(0.0, 0.0, 0.0, *at)) for obj in objects for at in _BASKETS]


def _sprite(cand: List[object], texture: int, flags: int, up: bool) -> List[object]:
    """One texture on a square of 2 m around the origin, flat or upright.

    The object that holds the textures shows a part of each on a square of its own.
    """
    vb, _, parts, _, binding = cand
    stride = _VERTEX_STRIDE[binding]
    square = b""
    for u, v in ((0.0, 1.0), (1.0, 1.0), (0.0, 0.0), (1.0, 0.0)):
        x, y = 2.0 * u - 1.0, 2.0 * v - 1.0
        square += struct.pack("<3f", *((x, -y, 0.0) if up else (x, 0.0, y))) + vb[12:16] + struct.pack("<4f", u, v, u, v)
    assert len(square) == 4 * stride
    part = parts[0]._replace(start=0, count=2, diffuse=texture, flags=flags, cull=False)
    return [square, struct.pack("<4H", 0, 1, 2, 3), [part], _vb_bounds(square, stride), binding]


def _lying_matrix(cand: List[object]) -> Tuple[float, ...]:
    """What lays a piece of debris on its flattest side, its origin under its middle."""
    x0, x1, y0, y1, z0, z1 = cand[3]
    size = (x1 - x0, y1 - y0, z1 - z0)
    flat = size.index(min(size))
    turn = _euler_xyz_mat4(math.pi / 2 if flat == 2 else 0.0, 0.0, math.pi / 2 if flat == 0 else 0.0)
    middle = _euler_xyz_mat4(0.0, 0.0, 0.0, -(x0 + x1) / 2, -(y0 + y1) / 2, -(z0 + z1) / 2)
    return _mat4_mul(_mat4_mul(middle, turn), _euler_xyz_mat4(0.0, 0.0, 0.0, 0.0, size[flat] / 2, 0.0))


def _upright(m: Tuple[float, ...]) -> Tuple[float, ...]:
    """The inverse of a matrix that turns and moves."""
    turn = tuple(m[c * 4 + r] if r < 3 and c < 3 else 0.0 for r in range(4) for c in range(4))
    back = [-sum(m[12 + k] * m[r * 4 + k] for k in range(3)) for r in range(3)]
    return (*turn[:12], *back, 1.0)


def _fade_volumes(dat: bytes, code: str) -> List[Tuple[List[Tuple[float, ...]], List[Tuple[int, ...]]]]:
    """The corners and triangles of DOA4's own fade volumes."""
    block = _dat_entry(dat, FADE_VOLUMES_ENTRY[code])
    if block[1:4] != b"XVP":
        raise ValueError("the stage's fade volumes are missing")
    volumes = []
    for i in range(struct.unpack_from(">I", block, 0x10)[0]):
        at = struct.unpack_from(">I", block, 0x14 + 4 * i)[0]
        faces = at + struct.unpack_from(">I", block, at + 0xC)[0]
        volumes.append(([tuple(round(v, 3) for v in struct.unpack_from(">3f", block, at + 0x24 + 12 * k))
                         for k in range(struct.unpack_from(">I", block, at + 0x20)[0])],
                        [struct.unpack_from(">3I", block, faces + 4 + 12 * k) for k in range(struct.unpack_from(">I", block, faces)[0])]))
    return volumes


def _fade_piece(model: int, vertices, triangles) -> Dict[str, object]:
    center = [(min(axis) + max(axis)) / 2 for axis in zip(*vertices)]
    return {"model_index": model, "sphere": [*center, max(math.dist(center, v) for v in vertices)],
            "vertices": vertices, "triangles": triangles}


def _ny_fades(model_objects: Sequence[Optional[int]], volumes) -> Dict[str, object]:
    pieces = []
    for volume, objects in _NY_FADES.items():
        for model, obj in enumerate(model_objects):
            if obj in objects:
                pieces.append(_fade_piece(model, *volumes[volume]))
                if volume in _NY_FADES_IN_PART:
                    pieces[-1]["min_alpha"] = _NY_FADE_FLOOR
    return {"reach": 0.0, "rate": 0.25, "pieces": pieces}  # DOA4: 0.1, for a camera that turns slower


def _group_fades(code: str, movers: Dict[int, List[int]], volumes) -> Dict[str, object]:
    pieces = []
    # DOA4's volumes of the palms are their trunks. DOA2U's fall camera comes down through the leaves.
    groups = [([volumes[k] for k in group.volumes] + [_box(((x - 5, y + 4.2, z - 5.5), (x + 5, y + 10.5, z + 5.5)))
                                                      for x, y, z, *_ in group.palms], movers[_FADE_GROUP_MODELS - i])
              for i, group in enumerate(FADE_GROUPS[code])]
    groups += [([volumes[item.volume]], movers[_BREAKABLE_MODELS - 2 * i][:1]) for i, item in enumerate(BREAKABLES.get(code, ()))]
    groups += [([volumes[group.volume]], movers[_LOOSE_MODELS - group.cart][:1]) for group in BALLOONS.get(code, ()) if group.cart is not None]
    for solids, models in groups:
        vertices: List[Tuple[float, ...]] = []
        triangles: List[Tuple[int, ...]] = []
        for corners, faces in solids:
            triangles += [tuple(k + len(vertices) for k in face) for face in faces]
            vertices += corners
        if not vertices:
            continue
        pieces += [_fade_piece(model, vertices, triangles) for model in models]
    return {"reach": 0.0, "rate": 0.1, "near": 0.5, "pieces": pieces}


def _market_effects(code: str, movers: Dict[int, List[int]], areas, lying) -> Dict[str, object]:
    """What moves and breaks in Seaside Market."""
    books: List[Dict[str, object]] = []
    for i, group in enumerate(FADE_GROUPS[code]):
        if not group.sway:
            continue
        degrees, period = group.sway
        for model in movers[_FADE_GROUP_MODELS - i]:
            instance: Dict[str, object] = {"pos": [round(v, 4) for v in _sway_pivot(group)], "phase": i * 97 % period}
            if group.volumes:
                instance["fade_model"] = model
            books.append({"frames": [model], "period": 1, "wobble": list(degrees),
                          "wobble_period": [period // 2 if axis == 0 else period for axis in range(3)], "instances": [instance]})
    books += _flag_books(code, movers)
    if code == "MK":
        books += _pennant_books(movers)
    sea = SEAS[code]
    books += [{"frames": [model], "period": 1, "scene": False, "instances": [{"pos": [0.0, 0.0, 0.0]}]}
              for obj in sea.mirrored for model in movers[obj]]
    area = areas[0]
    props = []
    for i, item in enumerate(BREAKABLES[code]):
        whole, broken = (movers[_BREAKABLE_MODELS - 2 * i - n] for n in (0, 1))
        prop: Dict[str, object] = {
            "kind": "shatter", "models": whole, "pos": list(item.place[:3]),
            "walls": [*area["wall_runs"][item.wall], doa4_collision.WALL_TYPES[doa4_collision.STALL_FRONT], area["wall_count"]],
            "trigger_radius": 0.9, "fade_model": whole[0],
            "shards": _shard_rows(_breakable_shards(item), movers, lying),
        }
        sound, *at = _BREAK_SOUNDS[code][item.wall]
        prop.update(sound=sound, sound_pos=at or prop["pos"], land_sound="bottle")
        if broken:
            prop["broken_models"] = broken
        if item.load:
            prop.update(wall_stays=True, max_angle=20.0 if item.load.endswith(("cart", "A", "B")) else 0.0)
        props.append(prop)
    effects: Dict[str, object] = {"flipbooks": books, "props": props, "loose": _loose(code, movers, areas)}
    if sea.mirrored:
        effects["mirror_y"] = sea.mirror_y
    return effects


def _split_walls(candidates: List[List[object]], outline) -> List[List[object]]:
    """Cut out what stands behind each side of the arena, so that the side can hide on its own.

    DOA4 has whole rooms and streets in one object. Each side's parts join into a few objects.
    Floors stay, and an object of a prop's size stays whole.
    """
    kept: List[List[object]] = []
    walls: Dict[Tuple[object, ...], List[object]] = {}
    for le_vb, le_ib, parts, bounds, binding in candidates:
        stride = _VERTEX_STRIDE[binding]
        points = [struct.unpack_from("<3f", le_vb, at) for at in range(0, len(le_vb), stride)]
        indices = struct.unpack(f"<{len(le_ib) // 2}H", le_ib)
        used = [points[n] for n in set(indices)]
        if max(max(axis) - min(axis) for axis in list(zip(*used))[::2]) <= 3:
            kept.append([le_vb, le_ib, parts, bounds, binding])
            continue
        split: Dict[Tuple[int, ...], List[Tuple[_Submesh, List[List[int]]]]] = {}
        for part in parts:
            runs: Dict[Tuple[int, ...], List[List[int]]] = {}
            last = None
            for i in range(part.count):
                tri = indices[part.start + i : part.start + i + 3]
                if len(set(tri)) < 3:
                    last = None
                    continue
                corners = [points[n] for n in tri]
                stays = not _in_reach(corners, outline) or _is_floor(*corners)
                sides = () if stays else tuple(_behind(corners, outline))
                if sides == last:
                    runs[sides][-1].append(tri[2])
                else:  # an odd triangle of a strip turns the other way
                    runs.setdefault(sides, []).append([tri[0]] * (i % 2) + list(tri))
                last = sides
            for sides, strips in runs.items():
                split.setdefault(sides, []).append((part, strips))
        for sides, pieces in split.items():
            new_ib, new_parts = b"", []
            for part, strips in pieces:
                strip = _stitch_strips(strips)
                new_parts.append(part._replace(start=len(new_ib) // 2, count=len(strip) // 2 - 2))
                new_ib += strip
            vb, ib = _used_vertices(le_vb, new_ib, stride)
            if not sides:
                kept.append([vb, ib, new_parts, bounds, binding])
                continue
            wall = walls.get((sides, binding))
            if wall is None or (len(wall[0]) + len(vb)) // stride > 0xFFFF:
                wall = walls[sides, binding] = [b"", b"", [], bounds, binding]
                kept.append(wall)
            base, first = len(wall[0]) // stride, len(wall[1]) // 2
            wall[0] += vb
            wall[1] += struct.pack(f"<{len(ib) // 2}H", *(n + base for n in struct.unpack(f"<{len(ib) // 2}H", ib)))
            wall[2] += [part._replace(start=part.start + first) for part in new_parts]
    return kept


def _box(points) -> Tuple[List[Tuple[float, ...]], List[Tuple[int, ...]]]:
    """The vertices and triangles of the box around the points."""
    xs, ys, zs = ((min(axis), max(axis)) for axis in zip(*points))
    return [(x, y, z) for x in xs for y in ys for z in zs], [
        (0, 1, 2), (1, 3, 2), (4, 5, 6), (5, 7, 6), (0, 1, 4), (1, 5, 4),
        (2, 3, 6), (3, 7, 6), (0, 2, 4), (2, 6, 4), (1, 3, 5), (3, 7, 5)]


def _fade_effects(shapes, outline, moving=frozenset(), walls=(), rails=()) -> Dict[str, object]:
    """Hide what stands between the camera and a fighter, for a stage with walls near its arena.

    An object outside the arena goes with its whole wall, once the camera is behind that wall;
    one at a corner goes with either wall. A small one inside goes by its own box, and all that stands in a rail by one. What surrounds
    the arena stays, and so do floors, low furniture and what lies beyond the camera's reach.
    walls is the outline that stops the fighters, which can reach past a side.
    """
    pieces = []
    for index, points in enumerate(shapes):
        if index in moving:
            continue
        (x0, x1), (y0, y1), (z0, z1) = ((min(axis), max(axis)) for axis in zip(*points))
        if y1 < 0.6 or not _in_reach(points, outline):
            continue
        vertices, triangles = [], []
        for side in _behind(points, outline, rails):
            if side >= len(outline):
                # The runtime looks from the camera to a fighter's middle, whose head or feet are behind the rail long before
                # that is. shortcut: 2 m is chosen by hand; test the whole body in fade_step if a rail hides too much.
                rail = [(x, y, z) for other in shapes if side in _behind(other, outline, rails)
                        for x, low, z in other if low < 1.5 for y in (0.0, 2.0)]
                vertices, triangles = _box(rail)
                break
            (ax, az), (bx, bz) = outline[side], outline[(side + 1) % len(outline)]
            length = math.hypot(bx - ax, bz - az)
            ux, uz = (bx - ax) / length, (bz - az) / length
            n = len(vertices)
            # Half a meter out, or a fighter leaning over the edge would hide the wall at their back.
            out = 0.5 + max([0.0] + [(z - az) * ux - (x - ax) * uz for x, z in walls])
            ax, az, bx, bz = ax - uz * out, az + ux * out, bx - uz * out, bz + ux * out
            vertices += [(x, y, z) for x, z in ((ax - ux, az - uz), (bx + ux, bz + uz)) for y in (-1.0, 4.0)]
            triangles += [(n, n + 1, n + 2), (n + 1, n + 3, n + 2)]
        if not vertices:
            if max(x1 - x0, z1 - z0) > 3:
                continue
            vertices, triangles = _box(points)
        center = [(min(axis) + max(axis)) / 2 for axis in zip(*vertices)]
        pieces.append({"model_index": index, "sphere": [*center, max(math.dist(center, v) for v in vertices)],
                       "vertices": vertices, "triangles": triangles})
    return {"fade": {"reach": 0.0, "rate": 0.1, "pieces": pieces}}


# A replay's camera can stand right behind a spectator, whose back would fill the picture.
_SPECTATOR_CLEAR = 3.5


def _place_spectators(actors, shapes, pieces, origin, outline) -> Dict[str, object]:
    """_spectators in the stage's space, hiding with the wall that they stand behind."""
    walls = {}
    for piece in pieces:
        walls.setdefault(tuple(_behind(shapes[piece["model_index"]], outline)), piece["model_index"])

    def place(pos) -> List[float]:
        return [round(v - o, 4) for v, o in zip(pos, origin)]

    def wall_of(joints, pos, yaw) -> int:
        cy, sy = math.cos(math.radians(yaw)), math.sin(math.radians(yaw))
        box = [(min(axis) - 0.1, max(axis) + 0.1) for axis in zip(*joints)]  # the flesh on the bones
        points = [(x * cy + z * sy + pos[0], y + pos[1], -x * sy + z * cy + pos[2]) for x in box[0] for y in box[1] for z in box[2]]
        return walls.get(tuple(_behind(points, outline)), -1) if _in_reach(points, outline) else -1

    for crowd in actors["crowds"]:
        joints = crowd.pop("joints")
        for member in crowd["members"]:
            member[:3] = place(member[:3])
            if "spin" not in crowd:
                member[5] = wall_of(joints, member[:3], member[3])
    for hopper in actors["hoppers"]:
        for perch in hopper["perches"]:
            perch["pos"] = place(perch["pos"])
        home = hopper["perches"][0]
        wall = wall_of(hopper.pop("joints"), home["pos"], home["yaw"])
        if wall >= 0:
            hopper["fade_model"] = wall
    return actors


def build_manifest(
    code: str,
    name: Optional[str],
    shapes,
    movers: Optional[Dict[int, List[int]]] = None,
    dust_model: Optional[int] = None,
    thumbnails: Optional[Tuple[Optional[str], Optional[str]]] = None,
    areas: Optional[List[Dict[str, object]]] = None,
    fade_volumes=None,
    actors: Optional[Dict[str, object]] = None,
    lying: Optional[Dict[int, Tuple[float, ...]]] = None,
    vault: Optional[List[List[int]]] = None,
    model_objects: Sequence[Optional[int]] = (),
) -> Dict[str, object]:
    """The stage.json the custom stage runtime reads (docs/stages.md, section 2.1)."""
    meta = DOA4_STAGE_META.get(code, {})
    outline = ARENAS.get(code, ARENAS["AQU"])
    col_outline, col_types = collision_outline_and_types(code)
    if areas:
        col_outline = areas[0].get("corners", ())
    movers = movers or {}
    moving = {i for models in movers.values() for i in models}
    if dust_model is not None:
        moving.add(dust_model)
    models = [{"model_index": i} for i in range(len(shapes)) if i not in moving]
    if code == "AQU" and 2 in movers:
        models.extend(_aqu_placements(movers))
    outlined = []
    for number, area_code in enumerate(STAGE_AREAS.get(code, (code,))):
        grid, types = COLLISION_GRIDS.get(area_code, _Grid()), collision_outline_and_types(area_code)[1]
        outlined.append({
            "subarea_index": number, "grid_w": grid.width, "grid_h": grid.height, "cell_size": 0.25, "height_scale": 1024.0,
            "base_y": grid.base_y, "min_x": grid.min_x, "min_z": grid.min_z,
            "max_x": grid.min_x + (grid.width - 1) * 0.25, "max_z": grid.min_z + (grid.height - 1) * 0.25,
            "wall_count": len(types) + 4 * len(COLLISION_BOXES.get(area_code, ())), "allow_fall": False,
        })
        if code == "NY":
            outlined[-1].update({"danger_walls": True, "danger_through": True, "next": [{"to": 1 - number}]})
        elif DANGER_WALL_TYPE in types:
            outlined[-1].update({"danger_walls": True, "danger_slam": True})
        if code in DANGER_FLOORS:
            outlined[-1]["danger_floor"] = DANGER_FLOORS[code]
    if code == "NY":
        lights = _fighter_lights(_NY_VERANDA_LIGHTS)
        lights[0]["ambient"] = _NY_VERANDA_AMBIENT
        outlined[1].update({"ceiling": _NY_VERANDA_CEILING, "fighter_lights": lights, "mirror_y": SEAS["NY"].mirror_y})
    manifest = {
        "name": name or meta.get("name", f"DOA4 {code}"),
        "source": {"game": "doa4", "stage": code},
        "sfx_bank_stage_id": meta.get("sfx_bank_stage_id", 18),
        "thumbnail_stage_id": meta.get("thumbnail_stage_id", 18),
        "shadow_intensity": meta.get("shadow", 0.25),
        "lighting": DOA4_LIGHTING.get(code, _DEFAULT_LIGHTING),
        "models": models,
        "areas": areas or outlined,
    }
    if model_objects and code == "NY":
        veranda = [i for i, obj in enumerate(model_objects) if obj in (1, SEAS["NY"].object) or obj is not None and obj <= _NY_REFLECTED]
        inside = [i for i, obj in enumerate(model_objects) if obj is not None and obj not in _NY_OUTSIDE and i not in veranda]
        manifest["area_models"] = [inside, veranda]
    if code in doa4_collision.STARTS:
        manifest["starts"] = [dict(zip(("x", "z", "yaw", "distance"), start)) for start in doa4_collision.STARTS[code]]
    for key in ("partner", "lower", "transitions"):
        if key in meta:
            manifest[key] = meta[key]
    if fade_volumes is not None and code in FADE_GROUPS:
        models += [{"model_index": i} for n, group in enumerate(FADE_GROUPS[code]) if not group.sway
                   for i in movers[_FADE_GROUP_MODELS - n]]
        manifest["effects"] = {"fade": _group_fades(code, movers, fade_volumes),
                               **_market_effects(code, movers, areas, lying)}
        manifest["effects"]["actors"] = {**(actors or {}), **_gulls(code, movers)}
        if actors:
            actors["chickens"]["walls_of"] = areas[0]["wall_count"]
    for row in areas or ():
        for key in ("wall_runs", "corners"):
            row.pop(key, None)
    if thumbnails is not None:
        if thumbnails[0]:
            manifest["thumbnail_4x3"] = thumbnails[0]
        if thumbnails[1]:
            manifest["thumbnail_16x9"] = thumbnails[1]
    if meta.get("fade_walls"):
        manifest["effects"] = _fade_effects(shapes, outline, moving, col_outline, doa4_vault.RAILS.get(code, ()))
        if "room" not in meta:  # A camera in the half meter before the moved test planes hides the wall too.
            manifest["effects"]["fade"]["near"] = 0.5
    if vault:
        manifest.setdefault("effects", {})["vault"] = {"rails": [list(rail) for rail in doa4_vault.RAILS[code]], "motions": vault}
    if "room" in meta:
        manifest.setdefault("effects", {})["room"] = {"ceiling": meta["room"]}
    if code in CAR_OBJECTS and movers:
        effects, origin = manifest.setdefault("effects", {}), meta.get("origin", (0.0, 0.0, 0.0))
        effects["traffic"] = _traffic(movers, origin)
    if code in FLIPBOOKS and movers:
        effects, origin = manifest.setdefault("effects", {}), meta.get("origin", (0.0, 0.0, 0.0))
        pieces = effects.get("fade", {}).get("pieces", ())
        effects["flipbooks"] = _flipbooks(code, movers, shapes, pieces, origin, outline)
    if code in PROJECTORS and movers:
        manifest.setdefault("effects", {})["projectors"] = _projectors(code, movers)
    if code == "RAY" and _RAY_FLASH in movers:
        manifest.setdefault("effects", {})["wall_burst"] = {
            "flash_model": movers[_RAY_FLASH][0],
            "arc_models": [movers[-200 - i][0] for i in range(len(_RAY_LIGHTNING_TEXS))],
            "shard_models": [movers[obj][0] for obj in _RAY_SHARDS], "shards": 128,
        }
    if code == "TS2" and movers:
        effects = manifest.setdefault("effects", {})
        pieces = effects.get("fade", {}).get("pieces", ())
        extra_models, ts2_books, ts2_props = _ts2_scripts(movers, shapes, pieces, outline)
        models.extend(extra_models)
        if ts2_books:
            effects.setdefault("flipbooks", []).extend(ts2_books)
        if ts2_props:
            effects.setdefault("props", []).extend(ts2_props)
    if code == "NY" and movers:
        effects = manifest.setdefault("effects", {})
        effects["fade"] = _ny_fades(model_objects, fade_volumes or ())
        extra_models, ny_books, ny_props = _ny_scripts(
            movers, effects["fade"]["pieces"], col_outline,
            [model_objects.index(obj) for obj in _NY_BLIND_BEAMS if obj in model_objects])
        models.extend(extra_models)
        if ny_books:
            effects.setdefault("flipbooks", []).extend(ny_books)
        if ny_props:
            effects.setdefault("props", []).extend(ny_props)
    if dust_model is not None:
        effects = manifest.setdefault("effects", {})
        effects["particles"] = _floor_dust_manifest(code, dust_model)
        if code in SPLASHES:
            effects["particles"].update(
                ring_models=[movers[_RING_MODELS - i][0] for i in range(len(SPLASHES[code][1]))],
                splash_models=[movers[_DROP_MODELS - i][0] for i in range(len(SPLASHES[code][3]))], water_y=SPLASHES[code][4],
                shore=[list(point) for point in SHORES[code]])
    if code in RAIN_OBJECTS and all(obj in movers for obj in RAIN_OBJECTS[code]):
        manifest.setdefault("effects", {})["rain"] = _rain(movers, meta.get("origin", (0.0, 0.0, 0.0)))
    if actors and code in SPECTATORS:
        effects = manifest.setdefault("effects", {})
        effects["actors"] = _place_spectators(actors, shapes, effects.get("fade", {}).get("pieces", ()),
                                              meta.get("origin", (0.0, 0.0, 0.0)), outline)
    return manifest


def convert_iso_stage(
    iso_path: str,
    stage_code: str,
    out_dir: Path,
    name: Optional[str] = None,
    thumb_4x3: Optional[Path] = None,
    thumb_16x9: Optional[Path] = None,
    thumbnail: Optional[Path] = None,
) -> Dict[str, object]:
    """Convert one DOA4 stage from an ISO into out_dir/{stage.xpr, collision.bin, stage.json}."""
    code = stage_code.upper()
    thumb_spec = DOA4_STAGE_THUMBNAILS.get(code)
    want_disc_4x3 = thumb_4x3 is None and thumbnail is None and thumb_spec is not None
    want_disc_16x9 = thumb_16x9 is None and thumbnail is None and thumb_spec is not None
    sp_stg_n: Optional[bytes] = None
    sp_stg_w: Optional[bytes] = None
    fs = open_source(iso_path)
    try:
        entries = inspector.parse_afs_directory(lambda off, length: fs.read_at("stg.afs", off, length))
        by_name = {e.name.upper(): e for e in entries}
        tp_entry = by_name.get(f"STAGE_{code}.TP") or by_name.get(f"STAGE_{code}.TPR")
        if tp_entry is None:
            raise KeyError(f"Stage {code!r} not found in stg.afs")
        tp_buf = fs.read_at("stg.afs", tp_entry.offset, tp_entry.size)
        if want_disc_4x3 or want_disc_16x9:
            spr_entries = inspector.parse_afs_directory(lambda off, length: fs.read_at("spr.afs", off, length))
            spr_by_name = {e.name.upper(): e for e in spr_entries}
            if want_disc_4x3 and "SPSTGN.XPR" in spr_by_name:
                e = spr_by_name["SPSTGN.XPR"]
                sp_stg_n = fs.read_at("spr.afs", e.offset, e.size)
            if want_disc_16x9 and "SPSTGW.XPR" in spr_by_name:
                e = spr_by_name["SPSTGW.XPR"]
                sp_stg_w = fs.read_at("spr.afs", e.offset, e.size)
        dat_entry = by_name.get(f"S{code}_DAT.BIN") if any(code in table for table in (SPECTATORS, doa4_collision.AREAS, FADE_VOLUMES_ENTRY)) else None
        dat_buf = fs.read_at("stg.afs", dat_entry.offset, dat_entry.size) if dat_entry is not None else b""
        moves: Dict[Tuple[str, str], bytes] = {}
        for archive in ("anm.afs", "mot.afs") if code in doa4_vault.RAILS else ():
            for e in inspector.parse_afs_directory(lambda off, length: fs.read_at(archive, off, length)):
                if e.name.lower() in doa4_vault.FILES:
                    moves[archive, e.name.lower()] = fs.read_at(archive, e.offset, e.size)
    finally:
        fs.close()

    xpr, stats = convert_xpr2_to_doa2u_xpr0(tp_buf, stage_code=code, dat_buf=dat_buf)
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "stage.xpr").write_bytes(xpr)
    levels = doa4_collision.AREAS.get(code)
    collision, areas = doa4_collision.build_collision(dat_buf, levels, stats["ground"]) if levels else (
        build_areas(code, stats["ground"]), None)
    vault = None
    if moves:
        motions, vault = doa4_vault.build_motions(lambda archive, file_name: moves[archive, file_name], len(collision))
        collision += motions
    (out_dir / "collision.bin").write_bytes(collision)

    t4_name: Optional[str] = None
    t16_name: Optional[str] = None
    src_4x3 = thumb_4x3 or thumbnail
    src_16x9 = thumb_16x9 or thumbnail
    if src_4x3 is not None:
        _write_external_thumbnail(src_4x3, out_dir / "thumb_4x3.png", widescreen=False)
        t4_name = "thumb_4x3.png"
    elif sp_stg_n is not None and thumb_spec is not None:
        (out_dir / "thumb_4x3.png").write_bytes(extract_doa4_thumbnail(sp_stg_n, thumb_spec[0], thumb_spec[1], False))
        t4_name = "thumb_4x3.png"
    if src_16x9 is not None:
        _write_external_thumbnail(src_16x9, out_dir / "thumb_16x9.png", widescreen=True)
        t16_name = "thumb_16x9.png"
    elif sp_stg_w is not None and thumb_spec is not None:
        (out_dir / "thumb_16x9.png").write_bytes(extract_doa4_thumbnail(sp_stg_w, thumb_spec[0], thumb_spec[1], True))
        t16_name = "thumb_16x9.png"

    manifest = build_manifest(code, name, stats["shapes"], stats["movers"], stats.get("dust_model"),
                              (t4_name, t16_name) if (t4_name or t16_name) else None, areas,
                              _fade_volumes(dat_buf, code) if code in FADE_VOLUMES_ENTRY else None, stats["actors"], stats["lying"], vault,
                              stats["model_objects"])
    (out_dir / "stage.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    # In a file of its own: players must have the same stage.json to meet online, and sounds need ffmpeg.
    files, sounds = doa4_stage_sounds.stage_sounds(iso_path, code)
    for file_name, data in files.items():
        (out_dir / file_name).write_bytes(data)
    if sounds:
        (out_dir / "sounds.json").write_text(json.dumps(sounds, indent=2) + "\n", encoding="utf-8", newline="\n")
    return stats


# The stages an import makes: as many as the game's 8 custom stage ids hold. MK2 is the beach below MK.
IMPORTED_STAGES = ("CP", "KYR", "MK", "MK2", "NY", "POL", "RAY", "TS2")


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Convert a DOA4 stage into a custom stage folder.")
    parser.add_argument("iso", help="Path to DOA4 ISO or extracted disc folder")
    which = parser.add_mutually_exclusive_group(required=True)
    which.add_argument("--stage", help="DOA4 stage code (e.g. AQU, POL, KYR)")
    which.add_argument("--all", action="store_true",
                       help="Convert the stages an import makes, each into its own folder doa4-<code> in --out")
    parser.add_argument("--out", required=True, help="Output folder, e.g. mods/doa4-stages/stages/doa4-pol")
    parser.add_argument("--name", help="Display name for stage.json")
    parser.add_argument("--thumbnail", type=Path, help="Stage picture image to crop into thumb_4x3.png and thumb_16x9.png")
    parser.add_argument("--thumb-4x3", type=Path, help="4:3 stage picture override")
    parser.add_argument("--thumb-16x9", type=Path, help="16:9 stage picture override")
    args = parser.parse_args(argv)
    if args.all:
        for number, code in enumerate(IMPORTED_STAGES, 1):
            print(f"DOA4 stage {number} of {len(IMPORTED_STAGES)}...", flush=True)
            convert_iso_stage(args.iso, code, Path(args.out) / f"doa4-{code.lower()}")
        return 0
    code = args.stage.upper()
    s = convert_iso_stage(args.iso, code, Path(args.out), args.name, args.thumb_4x3, args.thumb_16x9, args.thumbnail)
    print(f"Converted DOA4 {code} -> {args.out}: stage.xpr ({s['xpr0_total_size']:,} B, {s['objects']} objs, "
          f"{s['total_vertices']:,} verts, {s['total_indices']:,} idx, {s['textures']} tex)"
          + ("" if code in ARENAS or code in doa4_collision.AREAS else "; its walls are not fitted to the stage"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
