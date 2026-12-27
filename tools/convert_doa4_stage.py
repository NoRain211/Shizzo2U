# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 4 (Xbox 360) stage into a custom stage folder
(stage.xpr, collision.bin, stage.json; docs/stages.md, section 2.1).

AQU, KYR and POL use flat collision fitted to their playable floor meshes.
"""

from __future__ import annotations

import argparse
import json
import math
import struct
import sys
from pathlib import Path
from typing import Dict, List, NamedTuple, Optional, Sequence, Tuple

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from disc_source import Xdvdfs  # noqa: E402
import inspect_doa4_stage as inspector  # noqa: E402


# Xbox NV2A D3DFORMAT codes used in DOA2U XPR0 TEX descriptors.
XBOX_D3DFMT_A8R8G8B8 = 0x06
XBOX_D3DFMT_DXT1 = 0x0C
XBOX_D3DFMT_DXT3 = 0x0E
XBOX_D3DFMT_DXT5 = 0x0F

X360_TO_XBOX_D3DFMT: Dict[int, Tuple[int, int, int]] = {
    # x360_fmt: (xbox_d3dfmt, block_dim, bytes_per_block)
    0x12: (XBOX_D3DFMT_DXT1, 4, 8),
    0x13: (XBOX_D3DFMT_DXT3, 4, 16),
    0x14: (XBOX_D3DFMT_DXT5, 4, 16),
    0x06: (XBOX_D3DFMT_A8R8G8B8, 1, 4),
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
LIT, SPECULAR_IN_LIGHT, ADDITIVE, UNFOGGED, MIRROR, RAIN, SCROLL_SHIFT = 1, 2, 4, 8, 16, 32, 16
LAYER, MASK, RIPPLE, OPACITY = 1, 2, 5, 6
SECOND_UV = 0x100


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


# shortcut: use static perimeter collision until the dynamic stage data is understood.
# Clockwise outlines measured on the walkable meshes at y=0. AQU and POL
# ship the same unrelated test arena. KYR's DAT describes a different stage.
ARENAS = {
    "AQU": ((-4, -4), (-4, 4), (4, 4), (4, -4)),
    "KYR": ((-2, -3.5), (-2, 2.5), (3, 2.5), (3, -3.5)),
    "POL": ((-5.5, -5.65), (-4.55, -0.5), (-3.85, 0.5), (-2.25, 1.25),
            (2.25, 1.25), (3.85, 0.5), (4.55, -0.5), (5.5, -5.65)),
    "CP": ((-3.2, -6.5), (-3.2, 6.5), (3.0, 6.5), (3.0, -6.5)),
    "NY": ((-4.3, -3.9), (-4.3, 1.9), (7.1, 1.9), (7.1, -3.9)),
    # Six sides, so that each of the lab's curved rails lies behind one.
    "RAY": tuple((-5.6 * math.cos(i * math.pi / 3), 5.6 * math.sin(i * math.pi / 3)) for i in range(6)),
    "TS2": ((-3.1, -6.6), (-6.95, 2.6), (-2.9, 4.7), (2.9, 4.7), (6.95, 2.6), (3.1, -6.6)),
}


# Stops fighters but not the camera (camera_wall_type_passes, 0x33bc0), as the walls of
# stock stages do. CAMERA_WALL_TYPE holds the camera inside the fighting area too.
WALL_TYPE = 0x12
CAMERA_WALL_TYPE = 0x13


def build_flat_doa2u_heightmap(outline=ARENAS["AQU"], wall_type=WALL_TYPE) -> bytes:
    """Build the 83x83 quarter-unit grid used by 0x141720, with solid walls."""
    edges = list(zip(outline, outline[1:] + outline[:1]))
    vertices = 0x18 + align_up(83 * 83 * 2, 4)
    walls = vertices + 12 * len(edges)
    end = walls + 8 * len(edges)
    out = bytearray(16 + end)
    struct.pack_into("<4I6I", out, 0, 16, 0, 0, 0, 24, vertices, walls, end, 0, 0)
    for ix in range(83):
        x = (ix - 41) * 0.25
        for iz in range(83):
            z = (iz - 41) * 0.25
            if any((b - a) * (z - c) > (d - c) * (x - a) for (a, c), (b, d) in edges):
                struct.pack_into("<H", out, 40 + 2 * (ix * 83 + iz), 0xF000)
    for i, ((x, z), (nx, nz)) in enumerate(edges):
        angle = round(math.atan2(z - nz, nx - x) * 65536 / math.tau) & 0xFFFF
        struct.pack_into("<3f", out, 16 + vertices + i * 12, x, 4.0, z)
        struct.pack_into("<3HBB", out, 16 + walls + i * 8, i, (i + 1) % len(edges), angle, wall_type, 0)
    return bytes(out)


class _Map(NamedTuple):
    """A texture over a surface's first one."""
    texture: int
    role: int
    uv: int
    mode: int = 0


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
            flags |= SCROLLS.get(stage_code, {}).get(obj_idx, 0) << SCROLL_SHIFT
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
        # A floor over a mirror image goes to the list before it (1), under the fighters' shadows.
        floor = _opacity_uv(part) is not None
        struct.pack_into("<I", sub, 0x00, 0x80000001 if floor else 0x80000103 if part.blend else 0x80000000)
        struct.pack_into("<I", sub, 0x04, subblock_size)
        struct.pack_into("<I", sub, 0x0C, int(part.cull) | (8 if part.blend and not (part.cutout or floor) else 0))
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
            use = extra.role | (extra.mode + 1 if extra.role == LAYER else 0) << 4 | (SECOND_UV if extra.uv else 0)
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
    end = offs[index + 1] if index + 1 < count else len(dat_buf)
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
    orbit: Optional[Tuple[float, float, float]] = None,
) -> Dict[int, Tuple[float, ...]]:
    """Evaluate world matrices for one animation frame (DOA4 0x825625a0 / 0x82564770)."""
    root_obj = tree[0][0]
    root_pos = (frame_floats[0], frame_floats[1], frame_floats[2])
    by_obj = {obj_id: (par_obj, bind_pos) for obj_id, par_obj, bind_pos in tree}
    # Optional static orbit offset (radius along +X, local yaw_deg) so flipbook spin orbits cleanly.
    post = IDENTITY
    if orbit is not None:
        radius, bake_yaw, _ = orbit
        post = _euler_xyz_mat4(0.0, math.radians(bake_yaw), 0.0, radius, 0.0, 0.0)
    mats: Dict[int, Tuple[float, ...]] = {}

    def solve(obj_id: int) -> Tuple[float, ...]:
        if obj_id in mats:
            return mats[obj_id]
        par_obj, bind_pos = by_obj[obj_id]
        b = obj_id - root_obj
        rx, ry, rz = frame_floats[3 + b * 3 : 6 + b * 3]
        if par_obj not in by_obj:
            m = _mat4_mul(_euler_xyz_mat4(rx, ry, rz, *root_pos), post)
        else:
            m = _mat4_mul(_euler_xyz_mat4(rx, ry, rz, *bind_pos), solve(par_obj))
        mats[obj_id] = m
        return m

    for obj_id, _, _ in tree:
        solve(obj_id)
    return mats


def _bake_spectators(
    tp_buf: bytes,
    info: inspector.Xpr2StageInfo,
    submesh_map: Dict[Tuple[int, int], List[_Submesh]],
    dat_buf: bytes,
    stage_code: str,
) -> List[Tuple[int, List[List[object]], Tuple[float, float, float], Tuple[Tuple[float, float, float, float], ...], bool]]:
    """Bake rigid-bone DOA4 spectators/animals into static animation frames for effects.flipbooks."""
    groups = SPECTATORS.get(stage_code, ())
    if not groups or not dat_buf:
        return []
    trees = _hie_actor_trees(tp_buf)
    data_base = info.data_base
    # Pre-extract each bone's converted local VB and per-material strip index lists once.
    bone_cache: Dict[int, List[Tuple[bytes, _Submesh, Tuple[int, ...]]]] = {}

    def bone_parts(obj_id: int) -> List[Tuple[bytes, _Submesh, Tuple[int, ...]]]:
        if obj_id in bone_cache:
            return bone_cache[obj_id]
        out: List[Tuple[bytes, _Submesh, Tuple[int, ...]]] = []
        obj = info.obj_geos[obj_id]
        for gi, gd in enumerate(obj.geodecls):
            parts = [p for p in submesh_map.get((obj_id, gi), []) if p.count >= 3 and p.diffuse != 0xFFFFFFFF]
            if not parts:
                continue
            vb_desc, ib_desc = info.vertex_buffers[gd.vertex_buffer], info.index_buffers[gd.index_buffer]
            raw_vb = tp_buf[data_base + vb_desc.data_offset :][: vb_desc.size_bytes]
            raw_ib = tp_buf[data_base + ib_desc.data_offset :][: ib_desc.size_bytes]
            for part in parts:
                (first, second), part = _two_uv_sets(part, raw_vb, raw_ib, gd)
                le_vb = convert_vertex_buffer(raw_vb, gd, first, second, 0, None)
                strip = convert_index_buffer(raw_ib[part.start * 2 : (part.start + part.count) * 2], max_vertex=gd.vertex_count)
                if len(strip) < 6:
                    continue
                le_vb, strip = _used_vertices(le_vb, strip, _VERTEX_STRIDE[0])
                out.append((le_vb, part, struct.unpack(f"<{len(strip) // 2}H", strip)))
        bone_cache[obj_id] = out
        return out

    baked = []
    stride = _VERTEX_STRIDE[0]
    for grp in groups:
        tree = trees.get(grp.root_obj)
        blob = _dat_entry(dat_buf, grp.dat_entry)
        if not tree or len(blob) < 8:
            continue
        frame_count, frame_bytes = struct.unpack_from(">2I", blob, 0)
        needed = 3 + len(tree) * 3
        if frame_count == 0 or frame_bytes < needed * 4 or 8 + frame_count * frame_bytes > len(blob):
            continue
        samples = min(grp.sample_count, frame_count)
        frame_cands: List[List[object]] = []
        for s in range(samples):
            fi = s * frame_count // samples
            floats = struct.unpack_from(f">{needed}f", blob, 8 + fi * frame_bytes)
            mats = _eval_actor_bones(tree, floats, grp.orbit)
            vb_chunks: List[bytes] = []
            by_mat: Dict[Tuple[object, ...], Tuple[_Submesh, List[List[int]]]] = {}
            vert_base = 0
            for obj_id, _, _ in tree:
                m = mats[obj_id]
                for local_vb, part, idxs in bone_parts(obj_id):
                    vb_chunks.append(_place_vertices(local_vb, stride, True, m))
                    key = (part.diffuse, part.flags, part.blend, part.cutout, part.cull, part.maps, part.material)
                    by_mat.setdefault(key, (part, []))[1].append([i + vert_base for i in idxs])
                    vert_base += len(local_vb) // stride
            merged_vb = b"".join(vb_chunks)
            merged_ib = b""
            subblocks: List[_Submesh] = []
            for part, strips in by_mat.values():
                strip = _stitch_strips(strips)
                if len(strip) >= 6:
                    subblocks.append(part._replace(start=len(merged_ib) // 2, count=len(strip) // 2 - 2))
                    merged_ib += strip
            if subblocks:
                frame_cands.append([merged_vb, merged_ib, subblocks, _vb_bounds(merged_vb, stride), 0])
        if frame_cands:
            spin = (0.0, grp.orbit[2], 0.0) if grp.orbit is not None else (0.0, 0.0, 0.0)
            baked.append((frame_count, frame_cands, spin, grp.instances, grp.mirror))
    return baked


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
    moving = (CAR_OBJECTS.get(stage_code, set())
              .union(*(book[1] for book in FLIPBOOKS.get(stage_code, ())))
              .union(RAIN_OBJECTS.get(stage_code, ())))
    wet, ripples = WET_ROADS.get(stage_code, (None, ()))
    rain_objs = RAIN_OBJECTS.get(stage_code, ())
    for obj_idx, obj in enumerate(info.obj_geos):
        if placed and obj_idx not in placed or obj_idx in SKIP_OBJECTS.get(stage_code, ()):
            continue
        scripted = obj_idx in moving
        # An object with two-channel bump maps only carries the frames of a water effect.
        if any(0 <= part.diffuse < len(info.textures) and info.textures[part.diffuse].format_code == X360_FMT_8_8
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
                (first, second), part = _two_uv_sets(part, raw_vb, raw_ib, gd)
                if obj_idx == wet:
                    part = part._replace(maps=tuple(_Map(tex, RIPPLE, 0) for tex in ripples), flags=MIRROR | UNFOGGED)
                elif obj_idx in rain_objs:
                    part = part._replace(flags=RAIN | UNFOGGED, cull=False)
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
        if scripted:
            movers[obj_idx] = own
        elif own and (obj_idx in IN_PLACE.get(stage_code, ()) or not _is_loose_prop([(vb, ib[part.start * 2 : (part.start + part.count + 2) * 2], _VERTEX_STRIDE[binding])
                                       for vb, ib, parts, _, binding in own for part in parts])):
            candidates.extend(own)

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

    if stage_code == "POL":
        # shortcut: the upper gallery is open above its cornice. Mirror the
        # existing fresco across the opening until a separate roof mesh is found.
        ceiling = b"".join(
            struct.pack("<8f", x, 16.45, z, 0, -1, 0, u, v)
            for z, v in ((-53, 1), (-32, 0), (-11, 1))
            for x, u in ((-20, 0), (20, 1))
        )
        candidates.append([ceiling, struct.pack("<6H", *range(6)), [_Submesh(0, 4, 54)], _vb_bounds(ceiling), 0])

    ox, oy, oz = DOA4_STAGE_META.get(stage_code, {}).get("origin", (0, 0, 0))
    if (ox, oy, oz) != (0, 0, 0):
        for cand in candidates:
            cand[0] = _place_vertices(cand[0], _VERTEX_STRIDE[cand[4]], False, (*IDENTITY[:12], -ox, -oy, -oz, 1.0))

    if DOA4_STAGE_META.get(stage_code, {}).get("fade_walls"):
        candidates = _split_walls(candidates, ARENAS[stage_code])

    mover_models = {}
    for obj_idx, own in movers.items():
        mover_models[obj_idx] = list(range(len(candidates), len(candidates) + len(own)))
        candidates.extend(own)

    spectator_books = []
    for period, frame_cands, spin, instances, mirror in _bake_spectators(tp_buf, info, submesh_map, dat_buf, stage_code):
        first_idx = len(candidates)
        candidates.extend(frame_cands)
        spectator_books.append({
            "frames": list(range(first_idx, len(candidates))),
            "period": period,
            "spin": spin,
            "instances": instances,
            "mirror": mirror,
        })

    # 2. Only textures bound by retained draws consume slot space.
    used = sorted({tex for _, _, parts, _, _ in candidates for part in parts
                   for tex in (part.diffuse, *(extra.texture for extra in part.maps))})
    tex_index = {tex: i for i, tex in enumerate(used)}
    converted_vbs: List[bytes] = []
    obj_blocks: List[Tuple[bytearray, int, int]] = []
    total_verts = 0
    total_indices = 0
    total_subblocks = 0
    for cand in candidates:
        le_vb = bytes(cand[0])
        le_ib = bytes(cand[1])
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
    tex_cnt = len(used)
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
            if xfmt == XBOX_D3DFMT_A8R8G8B8:
                tdata = _morton_swizzle_2d(tdata, tw, th, 4)
            if not mips:
                fmt = encode_xbox_d3d8_tex_format(xfmt, tw, th, mip_levels=len(chain))
            mips.append(tdata)
        converted_texs.append((fmt, b"".join(mips)))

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
        "movers": mover_models,
        "spectators": spectator_books,
    }
    return bytes(out), stats


def _sun(pitch: int, yaw: int, color: Tuple[float, float, float]) -> Dict[str, object]:
    return {"type": "directional", "pitch": pitch, "yaw": yaw, "diffuse": color}


def _lamp(position: Tuple[float, float, float], color: Tuple[float, float, float],
          attenuation: Tuple[float, float, float], reach: float) -> Dict[str, object]:
    """A point light; attenuation is constant, linear and quadratic."""
    return {"type": "point", "position": position, "diffuse": color, "attenuation": attenuation, "range": reach}


def _lighting(sky, ground, scenery, fog, ambient, fighters, glow=None) -> Dict[str, object]:
    """A stage's light as DOA4 sets it: one set for the scenery, one for the fighters.

    fog is far distance and color, middle distance and color, near distance, and the amount at the middle.
    glow is the brightness from which a pixel spills light, how much of it, and the blur's radius.
    """
    far, far_color, middle, middle_color, near, amount = fog
    lighting = {
        # A DOA4 material takes half of a light (its diffuse color is 0.5); DOA2U's take all of it.
        "ambient": ambient, "lights": [{**light, "diffuse": [round(c / 2, 4) for c in light["diffuse"]]} for light in fighters],
        "fog": {"mode": 0},
        "scenery": {"sky": sky, "ground": ground, "lights": scenery, "fog": {
            "far": far, "far_color": [round(c / 255, 4) for c in far_color],
            "middle": middle, "middle_color": [round(c / 255, 4) for c in middle_color], "near": near, "amount": amount}},
    }
    if glow:
        # shortcut: half of DOA4's gain, since DOA2U's costumes are brighter than DOA4's and white ones
        # would glow all over. Use all of it once the glow can leave the fighters out.
        threshold, gain, radius = glow
        lighting["glow"] = {"threshold": threshold, "gain": [round(c / 2, 4) for c in gain], "radius": radius}
    return lighting


# Measured in DOA4's light and fog tables (docs/stages.md, section 4.1). AQU's entry is for another
# place than its file holds: one lamp 20 m off and black fog, over a mat under an open sky.
# shortcut: the fighters go without fog; DOA2U's has one color, and DOA4's use on fighters is not checked.
DOA4_LIGHTING: Dict[str, Dict[str, object]] = {
    "NY": _lighting(
        (0.4, 0.35, 0.3), (0.5, 0.45, 0.4), [_sun(0x0A00, yaw, (1.0, 1.0, 1.0)) for yaw in (0x8000, 0xC000, 0, 0x4000)],
        (12000.0, (255, 255, 255), 200.0, (110, 136, 204), 0.0, 0.5),
        (0.42, 0.42, 0.41), [_sun(0, 0xF400, (0.85, 0.75, 0.6)), _sun(0x0400, 0x7400, (0.52, 0.55, 0.58)),
                             _sun(0x0600, 0x3400, (0.48, 0.43, 0.38)), _sun(0x0400, 0xB400, (0.45, 0.45, 0.4))]),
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
    # shortcut: DOA4's 0x82685bf8 cycles 0x82bb6a28/0x82bb6b10/0x82bb6bf8 instead of 0x82c346b0[36]; hold 0x82bb6b10.
    "RAY": _lighting(
        (0.1, 0.3, 0.4), (0.1, 0.3, 0.4),
        [_lamp((0.268, -8.0, 0.537), (0.16, 0.19, 0.38), (1.0, 0.05, 0.001), 100.0),
         _sun(0xF400, 0x9000, (0.88, 0.18, 0.21)), _sun(0xC200, 0x9600, (0.1, 0.13, 0.05))],
        (11395.0, (249, 255, 255), 20.8, (101, 116, 132), 4.7, 0.46),
        (0.42, 0.42, 0.37), [_sun(0, 0xA200, (0.77, 0.71, 0.55)), _sun(0x0400, 0xF400, (0.55, 0.6, 0.85)),
                             _sun(0xFC00, 0x4800, (0.55, 0.66, 0.45)),
                             _lamp((4.77, 3.0, 1.51), (0.5, 0.3, 0.8), (1.0, 0.05, 0.001), 10.0)],
        ((0.85, 0.85, 0.85), (1.0, 1.0, 1.0), 3.0)),
    "KYR": _lighting(
        (0.33, 0.34, 0.35), (0.25, 0.31, 0.32),
        [_sun(0x2A00, 0x4A00, (1.0, 1.0, 1.0)), _sun(0xFA00, 0x0A00, (0.43, 0.41, 0.44)),
         _sun(0xEC00, 0xA600, (0.25, 0.25, 0.25)), _sun(0x4200, 0x6C00, (0.3, 0.28, 0.25))],
        (71.0, (145, 75, 0), 25.0, (145, 75, 0), -35.0, 0.5),
        (0.32, 0.32, 0.32), [_sun(0x0200, 0x5600, (0.66, 0.68, 0.75)), _sun(0xF800, 0xDC00, (0.25, 0.25, 0.48)),
                             _sun(0x0400, 0x9E00, (0.38, 0.36, 0.34)), _sun(0x0200, 0x2600, (0.45, 0.45, 0.26))]),
}
# For a stage not measured yet: a soft light from above.
_DEFAULT_LIGHTING = _lighting(
    (0.4, 0.4, 0.4), (0.3, 0.3, 0.3), [_sun(0x3000, 0x2000, (1.0, 1.0, 1.0)), _sun(0x2000, 0xA000, (0.5, 0.5, 0.5))],
    (10000.0, (0, 0, 0), 5000.0, (0, 0, 0), 5000.0, 0.0),
    (0.38, 0.38, 0.38), [_sun(0x1600, 0, (0.95, 0.95, 0.95)), _sun(0xCE00, 0, (0.3, 0.3, 0.3))])

# "room": the camera stays between the walls, as DOA4's does (0x8231f450), and under this height.
# shortcut: heights chosen to clear the ceiling (KYR, 3.0) and the partitions that hang between the
# Dojo's rooms (NY, 2.42). DOA4's own limits, if it has any here, were not found.
DOA4_STAGE_META: Dict[str, Dict[str, object]] = {
    "AQU": {"name": "DOA4 Tatami", "thumbnail_stage_id": 15},
    "KYR": {"name": "DOA4 Kyoto Room", "thumbnail_stage_id": 8, "fade_walls": True, "room": 2.7},
    "POL": {"name": "DOA4 Opera House", "sfx_bank_stage_id": 11, "thumbnail_stage_id": 10},
    # The origin is on the median. The fight is in the lane beside it.
    "CP": {"name": "DOA4 Casino Street", "origin": (4.4, 0.1, 0.0), "fade_walls": True},
    "NY": {"name": "DOA4 Dojo", "fade_walls": True, "room": 2.3},
    "RAY": {"name": "DOA4 Laboratory", "fade_walls": True},
    "TS2": {"name": "DOA4 Temple Hall", "fade_walls": True},
}

# The Casino's cars by the objects each one draws, with the glass last, and what drives them.
CAR_WHEEL = 0x184
CARS = ((0x158, 0x159, 0x110), (0x15E, 0x110), (0x17E, 0x180, 0x17F), (0x166, 0x168, 0x167))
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
)}
# The sheet of rain water under the street, and the images of ripples it shows in turn. The street's
# opacity lets it through in the puddles.
WET_ROADS = {"CP": (0x183, range(122, 146))}
# Falling rain and mist curtains (DOA4 CP 0x825b92c8, 0x825b9508, 0x825b9b00): cylinder and flat sheet.
RAIN_OBJECTS = {"CP": (0x151, 0x152)}


class _SpectatorGroup(NamedTuple):
    root_obj: int
    dat_entry: int
    sample_count: int
    instances: Tuple[Tuple[float, float, float, float], ...]
    orbit: Optional[Tuple[float, float, float]] = None  # (radius, bake_yaw_deg, spin_deg_per_frame)
    mirror: bool = False


# Spectators and animals active during a fight, measured from DOA4's placement tables and static ctors
# (docs/stages.md, section 4.1). POL, NY, KYR and AQU have none during a fight.
# shortcut: CP omits the 2 off-street block walkers CP[28..29] (0x82bd0ae0); RAY's path0 (0x8350e8d0) slight
# +Z indent (R=9.63..11.30 m) is simplified to a circle at R=10.8 m; TS2's 4 path monkeys (P0..P3) stay at
# their primary perch [0] without fighter-approach hopping to [1].
SPECTATORS: Dict[str, Tuple[_SpectatorGroup, ...]] = {
    # CP: 28 spectators CP[0..27] from 0x82bd01c0 (init 0x825b8258, beh->anim 0x825b6040, SCP_DAT.BIN[2..21]).
    "CP": (
        _SpectatorGroup(0, 13, 12, ((-8.958, 0.12, -11.336, 90.0), (-8.958, 0.12, 1.115, 90.0),
                                    (-8.958, 0.12, 5.831, 90.0), (8.951, 0.12, -1.505, -90.0))),
        _SpectatorGroup(15, 12, 12, ((-8.958, 0.09, -18.001, 90.0), (8.951, 0.12, 5.517, -90.0))),
        _SpectatorGroup(30, 12, 12, ((-8.958, 0.12, 0.298, 90.0), (8.951, 0.12, -18.555, -90.0))),
        _SpectatorGroup(30, 13, 12, ((-8.958, 0.09, -12.927, 90.0), (-8.958, 0.12, 11.007, 90.0),
                                     (8.951, 0.09, 13.023, -90.0))),
        _SpectatorGroup(75, 12, 12, ((-8.958, 0.09, -9.337, 90.0), (-8.958, 0.09, 4.9, 90.0),
                                     (8.951, 0.0, -7.125, -90.0), (8.951, 0.0, 6.389, -90.0))),
        _SpectatorGroup(0, 3, 6, ((16.75, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(0, 4, 6, ((34.5, 0.77, -7.6, 90.0), (16.25, 0.77, 4.22, 90.0), (18.83, 0.77, 3.34, 90.0))),
        _SpectatorGroup(30, 3, 6, ((23.01, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(30, 4, 6, ((16.34, 0.77, 5.16, 90.0), (21.28, 0.77, 3.49, 90.0))),
        _SpectatorGroup(45, 2, 6, ((19.42, 0.77, -5.0, -45.0), (24.77, 0.77, -5.0, -45.0))),
        _SpectatorGroup(45, 6, 6, ((17.8, 0.77, 5.0, 180.0),)),
        _SpectatorGroup(75, 3, 6, ((17.73, 0.77, -3.3, 180.0),)),
        _SpectatorGroup(75, 4, 6, ((16.31, 0.77, 3.44, 90.0), (23.92, 0.77, 3.44, 90.0))),
    ),
    # RAY: 53 scientists (38 standing at 0x82bb81c0..0x82bb8410, 15 walking on paths 0x8350e8d0/ec70/f110,
    # groups 0x82ecbfe8, anims 0x82ecbfb0, init 0x826884b8, SRAY_DAT.BIN[2..6]).
    "RAY": (
        _SpectatorGroup(0, 3, 12, (
            (-3.091, 0.053, -8.994, 18.0), (-1.192, 0.053, -9.383, 7.4), (0.716, 0.053, -9.448, -4.8),
            (7.13, 0.053, -6.161, -46.3), (8.995, 0.053, -3.076, -67.8), (7.943, 0.053, 5.149, -118.2),
            (6.516, 0.053, 6.839, -139.0), (4.095, 0.053, 8.53, -148.3), (-5.333, 0.053, 7.814, -211.6),
            (-7.937, 0.053, 5.127, -229.7), (-9.297, 0.053, -1.652, -276.5), (-8.333, 0.053, -4.385, -293.1),
        )),
        _SpectatorGroup(15, 3, 12, (
            (-2.606, 0.053, -9.143, 18.0), (0.141, 0.053, -9.493, 4.3), (2.529, 0.053, -9.12, -17.2),
            (7.56, 0.053, -5.646, -53.7), (9.163, 0.053, -2.499, -72.7), (7.313, 0.053, 5.991, -123.5),
            (5.689, 0.053, 7.567, -141.8), (-4.084, 0.053, 8.543, -203.1), (-6.986, 0.053, 6.374, -220.9),
            (-9.401, 0.053, -0.394, -264.7), (-9.171, 0.053, -2.235, -284.4), (-8.069, 0.053, -4.902, -293.1),
        )),
        _SpectatorGroup(30, 3, 12, (
            (-1.731, 0.053, -9.31, 18.0), (1.367, 0.053, -9.366, -7.5), (3.038, 0.053, -8.938, -17.2),
            (8.463, 0.053, -4.24, -58.9), (9.349, 0.053, -0.97, -82.7), (6.897, 0.053, 6.458, -133.6),
            (5.178, 0.053, 7.911, -148.3), (-4.595, 0.053, 8.301, -207.5), (-7.349, 0.053, 5.961, -229.7),
            (-9.388, 0.053, -0.964, -274.6), (-8.804, 0.053, -3.406, -288.1), (-7.019, 0.053, -6.294, -303.6),
        )),
        _SpectatorGroup(45, 5, 10, ((1.793, 0.023, 12.182, -211.5), (-1.813, 0.023, 12.148, -176.9))),
        _SpectatorGroup(60, 6, 12, tuple((0.0, -0.24, 0.0, i * 72.0) for i in range(5)), orbit=(10.8, 180.0, 0.1017)),
        _SpectatorGroup(75, 6, 12, tuple((0.0, -0.24, 0.0, i * 72.0 + 18.0) for i in range(5)), orbit=(13.0, 0.0, -0.0845)),
        _SpectatorGroup(90, 6, 12, tuple((0.0, -0.24, 0.0, i * 72.0 + 36.0) for i in range(5)), orbit=(8.534, 0.0, -0.1287)),
    ),
    # TS2: 20 Japanese macaques (S[0..15] at 0x82f3cb30..cfe0, P[0..3] at 0x82f3d030..dfc0,
    # ctors 0x82b37f00..cc00, anims 0x82161708..18 / 0x821612fc, STS2_DAT.BIN[3..47]).
    "TS2": (
        _SpectatorGroup(0, 12, 12, (
            (-5.769, 4.32, -5.932, 69.2), (-8.206, 4.234, -0.467, 86.5), (4.008, 5.362, -1.49, 270.3),
            (0.115, 4.649, -11.609, -0.1), (7.428, 0.995, -3.598, -61.9), (-4.55, 1.013, -4.162, 69.2),
        )),
        _SpectatorGroup(0, 13, 12, (
            (-6.567, 2.513, 1.903, 115.9), (-2.767, 5.352, 3.555, 115.9), (-2.312, 5.352, 1.355, 115.9),
            (1.197, 4.49, -11.588, -22.9), (9.136, 1.901, 0.488, -73.4), (2.366, 5.352, 1.642, 227.4),
            (4.134, 1.011, -5.196, -61.9),
        )),
        _SpectatorGroup(0, 14, 12, (
            (-3.262, 5.362, -1.199, 131.0), (0.377, 5.362, -0.541, 172.0),
            (2.684, 5.362, -1.007, 93.6), (0.024, 2.197, -8.55, -0.1),
        )),
        _SpectatorGroup(0, 8, 10, ((5.634, 3.2, -4.087, -61.9),)),
        _SpectatorGroup(0, 9, 10, ((4.726, 1.011, -3.703, -61.9),)),
        _SpectatorGroup(0, 11, 10, ((6.38, 1.011, -0.806, -61.9),)),
    ),
}
# The updates in which an object's texture runs past once: the median sign's message.
SCROLLS = {"CP": {0x160: 512}}
# Scenery at DOA4's origin that is no loose prop: that sign.
IN_PLACE = {"CP": {0x172}}
# Objects drawn only by custom shaders or unused texture carriers:
# RAY 146: moving spotlights (0x82689a70/0x82689b60);
# CP 0x6A..0x7E: unused water-ring quads; 0xDA..0xF1: dummy carriers for wet-road ripple textures 122..145.
SKIP_OBJECTS = {
    "RAY": {146},
    "CP": set(range(0x6A, 0x7F)) | set(range(0xDA, 0xF2)),
}


def _car_lane(x: float, forward: bool) -> List[Dict[str, object]]:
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
        {"frames": 625, "from": (x, y, begin), "to": (x, y, end)},
        {"frames": 120, "from": (x, y, end), "from_tangent": (0.0, 0.0, 20.0 * way),
         "to": (leave_x, y, leave_z), "to_tangent": (side * 20.0, 0.0, 0.0)},
    ]


def _traffic(models: Dict[int, List[int]], origin) -> Dict[str, object]:
    """The Casino's cars (DOA4's 0x825a9c18): four of each kind, on four lanes."""
    lanes = [_car_lane(x, forward) for x, forward in ((-6.0, True), (-2.25, True), (2.25, False), (6.0, False))]
    for lane in lanes:
        for part in lane:
            for end in ("from", "to"):
                part[end] = tuple(round(a - b, 4) for a, b in zip(part[end], origin))
    return {
        "interval": 150, "chances": [50, 50, 100, 100, 150, 200],
        "vehicles": [{"models": [i for obj in car for i in models[obj]], "count": 4, "wheel_models": models[CAR_WHEEL],
                      "wheels": [(x, 0.01, z) for x in (0.6354, -0.6354) for z in (0.1126, -2.6074)], "wheel_spin": 60.0,
                      # The car's box, wider by a fighter's body. shortcut: DOA4's damage was not measured.
                      "hit_low": (-1.2, -1.0, -3.85), "hit_high": (1.2, 0.9, 1.3), "hit_damage": 40}
                     for car in CARS],
        "lanes": lanes,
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
    """The signs and flames of a stage. One on a wall that can hide goes with it."""
    walls = {}
    for piece in pieces:
        walls.setdefault(tuple(_behind(shapes[piece["model_index"]], outline)), piece["model_index"])
    books = []
    for period, objects, place, *view in FLIPBOOKS.get(code, ()):
        pos, turn = place or ((0.0, 0.0, 0.0), 0.0)
        shift = [round(a - b, 4) for a, b in zip(pos, origin)]
        for frames in zip(*(movers[obj] for obj in objects)):
            instance: Dict[str, object] = {"pos": shift}
            points = [tuple(a + b for a, b in zip(p, shift)) for p in shapes[frames[0]]]
            wall = walls.get(tuple(_behind(points, outline)))
            if not turn and wall is not None and _in_reach(points, outline):
                instance["fade_model"] = wall
            book = {"frames": frames, "period": period, "rot": (0.0, turn, 0.0), "instances": [instance]}
            if view:
                book["mirror" if view[0] == "scene" else "scene"] = False
            books.append(book)
    return books


def _behind(points, outline) -> List[int]:
    """The sides of the arena that all the points are behind."""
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
    """Whether a triangle lies low and flat."""
    u, v = [q - p for p, q in zip(a, b)], [q - p for p, q in zip(a, c)]
    normal = (u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0])
    return max(a[1], b[1], c[1]) < 0.6 and abs(normal[1]) > 0.7 * math.hypot(*normal)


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


def _fade_effects(shapes, outline, moving=frozenset()) -> Dict[str, object]:
    """Hide what stands between the camera and a fighter, for a stage with walls near its arena.

    An object outside the arena goes with its whole wall, once the camera is behind that wall;
    one at a corner goes with either wall. A small one inside goes by its own box. What surrounds
    the arena stays, and so do floors, low furniture and what lies beyond the camera's reach.
    """
    pieces = []
    for index, points in enumerate(shapes):
        if index in moving:
            continue
        (x0, x1), (y0, y1), (z0, z1) = ((min(axis), max(axis)) for axis in zip(*points))
        if y1 < 0.6 or not _in_reach(points, outline):
            continue
        vertices, triangles = [], []
        for side in _behind(points, outline):
            (ax, az), (bx, bz) = outline[side], outline[(side + 1) % len(outline)]
            length = math.hypot(bx - ax, bz - az)
            ux, uz = (bx - ax) / length, (bz - az) / length
            n = len(vertices)
            # Half a meter out, or a fighter leaning over the edge would hide the wall at their back.
            ax, az, bx, bz = ax - uz / 2, az + ux / 2, bx - uz / 2, bz + ux / 2
            vertices += [(x, y, z) for x, z in ((ax - ux, az - uz), (bx + ux, bz + uz)) for y in (-1.0, 4.0)]
            triangles += [(n, n + 1, n + 2), (n + 1, n + 3, n + 2)]
        if not vertices:
            if max(x1 - x0, z1 - z0) > 3:
                continue
            vertices = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
            triangles = [(0, 1, 2), (1, 3, 2), (4, 5, 6), (5, 7, 6), (0, 1, 4), (1, 5, 4),
                         (2, 3, 6), (3, 7, 6), (0, 2, 4), (2, 6, 4), (1, 3, 5), (3, 7, 5)]
        center = [(min(axis) + max(axis)) / 2 for axis in zip(*vertices)]
        pieces.append({"model_index": index, "sphere": [*center, max(math.dist(center, v) for v in vertices)],
                       "vertices": vertices, "triangles": triangles})
    return {"fade": {"reach": 0.0, "rate": 0.1, "pieces": pieces}}


def _spectator_flipbooks(spectators, shapes, pieces, origin, outline) -> List[Dict[str, object]]:
    """Build effects.flipbooks entries for baked spectator/animal animations."""
    walls = {}
    for piece in pieces:
        walls.setdefault(tuple(_behind(shapes[piece["model_index"]], outline)), piece["model_index"])
    books = []
    for book_idx, spec in enumerate(spectators):
        frames = spec["frames"]
        period = spec["period"]
        spin = spec["spin"]
        spinning = any(v != 0.0 for v in spin)
        local_pts = shapes[frames[0]]
        (x0, x1), (y0, y1), (z0, z1) = ((min(a), max(a)) for a in zip(*local_pts))
        corners = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
        insts = []
        n = len(spec["instances"])
        for i, (px, py, pz, yaw) in enumerate(spec["instances"]):
            shift = [round(px - origin[0], 4), round(py - origin[1], 4), round(pz - origin[2], 4)]
            phase = ((i * period) // max(1, n) + book_idx * 17) % period
            entry: Dict[str, object] = {"pos": shift, "phase": phase}
            if yaw != 0.0:
                entry["rot"] = [0.0, yaw, 0.0]
            if walls and not spinning:
                rad = math.radians(yaw)
                cy, sy = math.cos(rad), math.sin(rad)
                world_pts = [(x * cy + z * sy + shift[0], y + shift[1], -x * sy + z * cy + shift[2]) for x, y, z in corners]
                wall = walls.get(tuple(_behind(world_pts, outline)))
                if wall is not None and _in_reach(world_pts, outline):
                    entry["fade_model"] = wall
            insts.append(entry)
        book: Dict[str, object] = {"frames": frames, "period": period, "instances": insts}
        if spinning:
            book["spin"] = list(spin)
        if not spec["mirror"]:
            book["mirror"] = False
        books.append(book)
    return books


def build_manifest(
    code: str,
    name: Optional[str],
    shapes,
    movers: Optional[Dict[int, List[int]]] = None,
    spectators: Optional[List[Dict[str, object]]] = None,
) -> Dict[str, object]:
    """The stage.json the custom stage runtime reads (docs/stages.md, section 2.1)."""
    meta = DOA4_STAGE_META.get(code, {})
    outline = ARENAS.get(code, ARENAS["AQU"])
    movers = movers or {}
    spectators = spectators or []
    moving = {i for models in movers.values() for i in models} | {i for spec in spectators for i in spec["frames"]}
    manifest = {
        "name": name or meta.get("name", f"DOA4 {code}"),
        "source": {"game": "doa4", "stage": code},
        "sfx_bank_stage_id": meta.get("sfx_bank_stage_id", 18),
        "thumbnail_stage_id": meta.get("thumbnail_stage_id", 18),
        "shadow_intensity": 0.25,
        "lighting": DOA4_LIGHTING.get(code, _DEFAULT_LIGHTING),
        "models": [{"model_index": i} for i in range(len(shapes)) if i not in moving],
        "areas": [{
            "subarea_index": 0, "grid_w": 83, "grid_h": 83, "cell_size": 0.25, "height_scale": 1024.0, "base_y": 0.0,
            "min_x": -10.25, "min_z": -10.25, "max_x": 10.25, "max_z": 10.25, "wall_count": len(outline), "allow_fall": False,
        }],
    }
    if meta.get("fade_walls"):
        manifest["effects"] = _fade_effects(shapes, outline, moving)
    if "room" in meta:
        manifest.setdefault("effects", {})["room"] = {"ceiling": meta["room"]}
    origin = meta.get("origin", (0.0, 0.0, 0.0))
    if movers:
        effects = manifest.setdefault("effects", {})
        effects["traffic"] = _traffic(movers, origin)
        effects["flipbooks"] = _flipbooks(code, movers, shapes, effects["fade"]["pieces"], origin, outline)
        if all(obj in movers for obj in RAIN_OBJECTS.get(code, ())):
            effects["rain"] = _rain(movers, origin)
    if spectators:
        effects = manifest.setdefault("effects", {})
        pieces = effects.get("fade", {}).get("pieces", ())
        effects.setdefault("flipbooks", []).extend(_spectator_flipbooks(spectators, shapes, pieces, origin, outline))
    return manifest


def convert_iso_stage(iso_path: str, stage_code: str, out_dir: Path, name: Optional[str] = None) -> Dict[str, object]:
    """Convert one DOA4 stage from an ISO into out_dir/{stage.xpr, collision.bin, stage.json}."""
    code = stage_code.upper()
    fs = Xdvdfs(iso_path)
    try:
        entries = inspector.parse_afs_directory(lambda off, length: fs.read_at("stg.afs", off, length))
        by_name = {e.name.upper(): e for e in entries}
        tp_entry = by_name.get(f"STAGE_{code}.TP") or by_name.get(f"STAGE_{code}.TPR")
        if tp_entry is None:
            raise KeyError(f"Stage {code!r} not found in stg.afs")
        tp_buf = fs.read_at("stg.afs", tp_entry.offset, tp_entry.size)
        dat_entry = by_name.get(f"S{code}_DAT.BIN") if code in SPECTATORS else None
        dat_buf = fs.read_at("stg.afs", dat_entry.offset, dat_entry.size) if dat_entry is not None else b""
    finally:
        fs.close()

    xpr, stats = convert_xpr2_to_doa2u_xpr0(tp_buf, stage_code=code, dat_buf=dat_buf)
    outline = ARENAS.get(code, ARENAS["AQU"])
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "stage.xpr").write_bytes(xpr)
    (out_dir / "collision.bin").write_bytes(
        build_flat_doa2u_heightmap(outline, CAMERA_WALL_TYPE if "room" in DOA4_STAGE_META.get(code, {}) else WALL_TYPE))
    manifest = build_manifest(code, name, stats["shapes"], stats["movers"], stats["spectators"])
    (out_dir / "stage.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
    return stats


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Convert a DOA4 stage into a custom stage folder.")
    parser.add_argument("iso", help="Path to DOA4 ISO")
    parser.add_argument("--stage", required=True, help="DOA4 stage code (e.g. AQU, POL, KYR)")
    parser.add_argument("--out", required=True, help="Output folder, e.g. mods/doa4-stages/stages/doa4-pol")
    parser.add_argument("--name", help="Display name for stage.json")
    args = parser.parse_args(argv)
    code = args.stage.upper()
    s = convert_iso_stage(args.iso, code, Path(args.out), args.name)
    print(f"Converted DOA4 {code} -> {args.out}: stage.xpr ({s['xpr0_total_size']:,} B, {s['objects']} objs, "
          f"{s['total_vertices']:,} verts, {s['total_indices']:,} idx, {s['textures']} tex)"
          + ("" if code in ARENAS else "; its walls are not fitted to the stage"))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
