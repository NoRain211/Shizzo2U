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
from typing import Dict, List, NamedTuple, Optional, Tuple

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
    light_uv: Optional[int] = None,
    binding: int = 0,
    opacity: int = 0xFF,
) -> bytes:
    """Write positions, normals or colors, and UVs for the selected mesh binding."""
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
    if light_uv is not None and (light_uv not in coords or uv_index not in coords):
        raise ValueError("Missing stage lightmap or diffuse coordinates")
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
            color = opacity << 24 | 0xFFFFFF if color_off is None else struct.unpack_from(">I", raw_vb, base + color_off)[0]
            struct.pack_into("<3fI4f", out, v * 32, px, py, pz, color, *uv(base, uv_index), *uv(base, light_uv))
            continue
        nx, ny, nz = 0.0, 1.0, 0.0
        if norm_off is not None and base + norm_off + 4 <= len(raw_vb):
            if norm_type == "FLOAT3" and base + norm_off + 12 <= len(raw_vb):
                nx, ny, nz = struct.unpack_from(">3f", raw_vb, base + norm_off)
            else:
                word = struct.unpack_from(">I", raw_vb, base + norm_off)[0]
                nx, ny, nz = unpack_hendec3n(word)

        struct.pack_into("<8f", out, v * output_stride, px, py, pz, nx, ny, nz, *uv(base, uv_index))
        if binding == 2:
            struct.pack_into("<2f", out, v * output_stride + 32, *uv(base, light_uv))

    return bytes(out)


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

    if not strips:
        return b""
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
}


# Stops fighters but not the camera (camera_wall_type_passes, 0x33bc0), as the walls of
# stock stages do. A type the camera respects pins it inside the fighting area.
WALL_TYPE = 0x12


def build_flat_doa2u_heightmap(outline=ARENAS["AQU"]) -> bytes:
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
        struct.pack_into("<3HBB", out, 16 + walls + i * 8, i, (i + 1) % len(edges), angle, WALL_TYPE, 0)
    return bytes(out)


class _Submesh(NamedTuple):
    start: int
    count: int
    diffuse: int
    uv: int
    lightmap: int
    light_uv: Optional[int]
    material: Tuple[float, ...] = ()
    lit: bool = True
    blend: bool = False
    cutout: bool = False
    cull: bool = False
    opacity: int = 0xFF


def _extract_mdlgeo_submeshes(tp_buf: bytes) -> Dict[Tuple[int, int], List[_Submesh]]:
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
            # Material 35 (the opera floor) stores a white reflection mask at
            # slot zero. Its diffuse map and matching UVs are in slot one.
            shader = struct.unpack_from(">I", mdl_geo, abs_s + 0x30)[0] if abs_s + 0x34 <= len(mdl_geo) else 0
            uv = 1 if shader == 35 and tex_slot_cnt >= 2 else 0
            # Shader 12 uses a generated reflection, not a baked lightmap.
            # For tatami (42) use the cloudy shading, not the grayscale seam masks.
            light_uv = {20: 1, 23: 1, 29: 1, 34: 1, 35: 2, 41: 1, 42: 2, 52: 1}.get(shader)
            if tex_slot_cnt and abs_s + tex_tbl_off + (tex_slot_cnt - 1) * 0x40 + 12 > len(mdl_geo):
                raise ValueError("Stage texture table exceeds model bounds")
            textures = [struct.unpack_from(">I", mdl_geo, abs_s + tex_tbl_off + i * 0x40 + 8)[0]
                        for i in range(tex_slot_cnt)]
            diffuse = textures[uv] if textures else -1
            lightmap = textures[light_uv] if light_uv is not None and light_uv < len(textures) else -1
            if lightmap in (-1, 0xFFFFFFFF):
                lightmap, light_uv = -1, None
            material = ()
            blend = cutout = cull = 0
            if tex_tbl_off >= 0xB4 and abs_s + 0xB4 <= len(mdl_geo):
                material = struct.unpack_from(">13f", mdl_geo, abs_s + 0x80)
                if not all(math.isfinite(value) for value in material):
                    raise ValueError("Non-finite stage material")
                blend, cutout, cull = (struct.unpack_from(">I", mdl_geo, abs_s + n)[0] for n in (0x50, 0x60, 0x70))
            # The cloud layer modulates the lit relief. Baked lightmaps already include shading.
            lit = light_uv is None or shader == 42
            # shortcut: one opacity for the opera floor, the mean of its mask (198..255);
            # a second alpha stage would keep the mask's clouds.
            opacity = 0xE8 if shader == 35 and blend else 0xFF
            result.setdefault((obj_idx, gd_local), []).append(
                _Submesh(start_idx, idx_cnt, diffuse, uv, lightmap, light_uv, material, lit,
                         bool(blend), bool(cutout), bool(cull), opacity)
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
        tex_index, lightmap = part.diffuse, part.lightmap
        tex_count = 2 if lightmap >= 0 else int(tex_index >= 0)
        subblock_size = 0x80 + tex_count * 0x10
        sub = bytearray(subblock_size)
        # Block type 3 goes to the depth-sorted blended list (0x288aa0); 0x100 sorts it by
        # its own sphere (0x2871c0). Render states (0x286c00): 1 culls, 8 keeps depth unwritten.
        # The opera floor goes to the list before it (1), under the fighters' shadows.
        floor = part.opacity < 0xFF
        struct.pack_into("<I", sub, 0x00, 0x80000001 if floor else 0x80000103 if part.blend else 0x80000000)
        struct.pack_into("<I", sub, 0x04, subblock_size)
        struct.pack_into("<I", sub, 0x0C, int(part.cull) | (8 if part.blend and not (part.cutout or floor) else 0))
        struct.pack_into("<4f", sub, 0x10, *_bounding_sphere(le_vb, stride, indices_le, part.start, part.count + 2))
        # Source color records use padding in the alpha lanes. Opacity comes from the texture.
        mat = part.material or (1, 1, 1, 0, 0.5, 0.5, 0.5, 0, 0, 0, 0, 0, 0)
        struct.pack_into("<4f", sub, 0x20, *mat[:3], 1.0)
        # Stock materials reflect the whole ambient; DOA4's 0.5 darkens the shaded sides.
        struct.pack_into("<4f", sub, 0x30, 1.0, 1.0, 1.0, 1.0)
        struct.pack_into("<4f", sub, 0x40, *mat[8:11], 1.0)
        struct.pack_into("<f", sub, 0x60, mat[12])
        struct.pack_into("<I", sub, 0x64, tex_count)
        # shortcut: omit the tatami highlight until its specular masks are supported.
        lighting = int(binding != 3 and part.lit)
        if lighting and lightmap < 0 and mat[12] > 0:
            lighting |= 2
        struct.pack_into("<I", sub, 0x68, lighting)
        struct.pack_into("<I", sub, 0x6C, 0xFFFFFFFF)
        if tex_count:
            # MODULATE(texture, diffuse) preserves cutout alpha and vertex shading.
            # The three stages use -1.5 LOD bias. DOA2U counts negative half steps.
            struct.pack_into("<4I", sub, 0x70, tex_index, 0, 1, 3 << 8)
        if lightmap >= 0:
            # Mode 9 modulates CURRENT. Texcoord mode 5 selects UV1 in game_render_state.
            struct.pack_into("<4I", sub, 0x80, lightmap, 0, 9, (5 << 24) | (3 << 8))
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


DOA2U_STAGE_XPR_MAX_BYTES = 0x600000  # 6 MB: exact DOA2U stage slot XPR buffer


def _downscale_texture_2x(
    data: bytes, width: int, height: int, block_dim: int, bpb: int
) -> Tuple[bytes, int, int]:
    """Halve a linear texture's dimensions (2x box/block subsample) to fit DOA2U's 6 MB slot."""
    new_w = max(block_dim, width // 2)
    new_h = max(block_dim, height // 2)
    if new_w == width and new_h == height:
        return data, width, height
    bw = max(1, (width + block_dim - 1) // block_dim)
    bh = max(1, (height + block_dim - 1) // block_dim)
    nbw = max(1, (new_w + block_dim - 1) // block_dim)
    nbh = max(1, (new_h + block_dim - 1) // block_dim)
    out = bytearray(nbw * nbh * bpb)
    for y in range(nbh):
        sy = min(bh - 1, y * 2)
        for x in range(nbw):
            sx = min(bw - 1, x * 2)
            src_off = (sy * bw + sx) * bpb
            dst_off = (y * nbw + x) * bpb
            if src_off + bpb <= len(data):
                out[dst_off : dst_off + bpb] = data[src_off : src_off + bpb]
    return bytes(out), new_w, new_h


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


def convert_xpr2_to_doa2u_xpr0(
    tp_buf: bytes, max_xpr_bytes: int = DOA2U_STAGE_XPR_MAX_BYTES, *, stage_code: str = ""
) -> Tuple[bytes, Dict[str, object]]:
    """Convert a DOA4 XPR2 stage_<CODE>.tp into a DOA2U XPR0 stage.xpr binary."""
    info = inspector.parse_xpr2(tp_buf)
    data_base = info.data_base
    submesh_map = _extract_mdlgeo_submeshes(tp_buf)

    # 1. Convert geometry: one object per vertex stream and pair of texture coordinates.
    # Collect candidate objects first so we can resolve overlapping flat base planes (e.g. AQU).
    candidates: List[List[object]] = []
    for obj_idx, obj in enumerate(info.obj_geos):
        for local_gd_idx, gd in enumerate(obj.geodecls):
            groups: List[List[_Submesh]] = []
            for part in submesh_map.get((obj_idx, local_gd_idx), []):
                if part.count < 3 or part.diffuse == 0xFFFFFFFF:
                    continue
                if part.diffuse >= len(info.textures) or part.lightmap >= len(info.textures):
                    raise ValueError("Invalid stage diffuse or lightmap index")
                for group in groups:
                    if part.uv == group[0].uv and len({p.light_uv for p in (*group, part)} - {None}) < 2:
                        group.append(part)
                        break
                else:
                    groups.append([part])
            if not groups:
                continue
            if gd.vertex_buffer >= len(info.vertex_buffers) or gd.index_buffer >= len(info.index_buffers):
                raise ValueError("Stage stream names a missing buffer")
            vb_desc, ib_desc = info.vertex_buffers[gd.vertex_buffer], info.index_buffers[gd.index_buffer]
            raw_vb = tp_buf[data_base + vb_desc.data_offset :][: vb_desc.size_bytes]
            raw_ib = tp_buf[data_base + ib_desc.data_offset :][: ib_desc.size_bytes]
            colored = any(el.usage_name == "COLOR" and el.usage_index == 0 for el in gd.elements)

            for group in groups:
                light_uv = next((part.light_uv for part in group if part.light_uv is not None), None)
                # Keep normals for mixed streams. Fully baked geometry can use the smaller color binding.
                binding = 0
                if colored or not any(part.lit for part in group):
                    binding = 3
                elif light_uv is not None:
                    binding = 2
                stride = _VERTEX_STRIDE[binding]
                opacity = min(part.opacity for part in group)
                le_vb = convert_vertex_buffer(raw_vb, gd, group[0].uv, light_uv, binding, opacity)

                bounds = _vb_bounds(le_vb, stride)
                # Skip flat Z=0 origin overlay/curtain/billboard templates (e.g. POL Obj[0..9], Obj[15]).
                if (
                    len(info.obj_geos) > 1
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
                candidates.append([le_vb, le_ib, subblocks, bounds, binding])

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
        candidates.append([ceiling, struct.pack("<6H", *range(6)), [_Submesh(0, 4, 54, 0, -1, None)], _vb_bounds(ceiling), 0])

    # 2. Only textures bound by retained draws consume slot space.
    used = sorted({tex for _, _, parts, _, _ in candidates for part in parts for tex in (part.diffuse, part.lightmap) if tex >= 0})
    tex_index = {tex: i for i, tex in enumerate(used)}
    converted_vbs: List[bytes] = []
    obj_blocks: List[Tuple[bytearray, int, int]] = []
    total_verts = 0
    total_indices = 0
    total_subblocks = 0
    for cand in candidates:
        le_vb = bytes(cand[0])
        le_ib = bytes(cand[1])
        subblocks = [part._replace(diffuse=tex_index.get(part.diffuse, -1),
                                   lightmap=tex_index.get(part.lightmap, -1)) for part in cand[2]]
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

    # Fit textures into DOA2U's 6 MB (0x600000) stage slot budget by progressively
    # halving the largest textures when total XPR0 size would exceed max_xpr_bytes.
    res_section_len = len(converted_vbs) * 12 + tex_cnt * 20 + 4
    header_size = align_up(12 + 8 + len(mdl_buf) + res_section_len, 0x800)
    vb_data_bytes = sum(align_up(len(vb), 128) for vb in converted_vbs)
    tex_budget = max_xpr_bytes - header_size - vb_data_bytes
    if used and used[-1] >= len(info.textures):
        raise ValueError("Missing stage texture")
    textures = [info.textures[i] for i in used]
    levels = [0] * len(textures)
    sizes = []
    chains = []
    for tex in textures:
        _, block, bpb = X360_TO_XBOX_D3DFMT[tex.format_code]
        tw, th = tex.width, tex.height
        chain = [(tw, th, tex.data_offset)]
        # Xbox 360 levels are padded to macro tiles. Stop before the packed mip tail.
        offset = tex.mip_offset
        while tex.tiled and offset and len(chain) < tex.mip_levels and min(tw, th) >= 64:
            tw, th = tw // 2, th // 2
            chain.append((tw, th, offset))
            offset += align_up(tw // block, 32) * align_up(th // block, 32) * bpb
        chains.append(chain)
        sizes.append(sum(max(1, w // block) * max(1, h // block) * bpb for w, h, _ in chain))
    while max_xpr_bytes > 0 and sum(align_up(n, 128) for n in sizes) > tex_budget:
        if not sizes or max(sizes) <= 256:
            raise ValueError("Stage geometry and textures exceed the XPR slot")
        i = sizes.index(max(sizes))
        _, block, bpb = X360_TO_XBOX_D3DFMT[textures[i].format_code]
        if len(chains[i]) > 1:
            w, h, _ = chains[i].pop(0)
            sizes[i] -= (w // block) * (h // block) * bpb
        else:
            levels[i] += 1
            sizes[i] //= 4

    converted_texs: List[Tuple[int, bytes]] = []
    for tex, chain, level in zip(textures, chains, levels):
        xfmt, block, bpb = X360_TO_XBOX_D3DFMT[tex.format_code]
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
            for _ in range(level):
                tdata, tw, th = _downscale_texture_2x(tdata, tw, th, block, bpb)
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

    if max_xpr_bytes > 0 and total_size > max_xpr_bytes:
        raise ValueError("Converted stage exceeds the XPR slot")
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
        "bounds": [cand[3] for cand in candidates],
    }
    return bytes(out), stats


def _sun(pitch: int, color: Tuple[float, float, float], yaw: int = 0) -> Dict[str, object]:
    return {"type": "directional", "pitch": pitch, "yaw": yaw, "diffuse": color}


# shortcut: lights matched by eye to retail DOA2U interiors; DOA4's own rig is in its executable.
# Without them a stage inherits its placeholder id's lights and grey fog.
_DEFAULT_LIGHTING = {"ambient": (0.38, 0.38, 0.38), "lights": [_sun(5632, (0.95, 0.95, 0.95)), _sun(52736, (0.3, 0.3, 0.3))]}
DOA4_STAGE_META: Dict[str, Dict[str, object]] = {
    "AQU": {"name": "DOA4 Tatami", "thumbnail_stage_id": 15, "lighting": {
        "ambient": (0.4, 0.4, 0.42), "lights": [_sun(5632, (0.95, 0.95, 0.92)), _sun(52736, (0.25, 0.3, 0.38))]}},
    "KYR": {"name": "DOA4 Kyoto Room", "thumbnail_stage_id": 8, "fade_walls": True, "lighting": {
        "ambient": (0.34, 0.31, 0.27), "lights": [_sun(5632, (0.95, 0.85, 0.7)), _sun(52736, (0.35, 0.3, 0.25))]}},
    "POL": {"name": "DOA4 Opera House", "sfx_bank_stage_id": 11, "thumbnail_stage_id": 10, "lighting": {
        "ambient": (0.3, 0.29, 0.25), "lights": [_sun(4096, (1.1, 1.0, 0.85)), _sun(52736, (0.45, 0.35, 0.3))]}},
}


def _fade_effects(bounds, outline) -> Dict[str, object]:
    """Hide what stands between the camera and a fighter, for a room no larger than its arena.

    An object outside the arena goes with its whole wall, once the camera is behind that wall.
    One inside goes by its own box. The floor and ceiling stay, and so does low furniture.
    """
    pieces = []
    for index, (x0, x1, y0, y1, z0, z1) in enumerate(bounds):
        for (ax, az), (bx, bz) in zip(outline, outline[1:] + outline[:1]):
            length = math.hypot(bx - ax, bz - az)
            ux, uz = (bx - ax) / length, (bz - az) / length
            if min(ux * (z - az) - uz * (x - ax) for x in (x0, x1) for z in (z0, z1)) > -0.06:
                ends = ((ax - ux, az - uz), (bx + ux, bz + uz))
                vertices = [(x, y, z) for x, z in ends for y in (-1.0, 4.0)]
                triangles = [(0, 1, 2), (1, 3, 2)]
                break
        else:
            xs, zs = zip(*outline)
            if y1 < 0.6 or (x0 <= min(xs) and x1 >= max(xs) and z0 <= min(zs) and z1 >= max(zs)):
                continue
            vertices = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]
            triangles = [(0, 1, 2), (1, 3, 2), (4, 5, 6), (5, 7, 6), (0, 1, 4), (1, 5, 4),
                         (2, 3, 6), (3, 7, 6), (0, 2, 4), (2, 6, 4), (1, 3, 5), (3, 7, 5)]
        center = [(min(axis) + max(axis)) / 2 for axis in zip(*vertices)]
        pieces.append({"model_index": index, "sphere": [*center, max(math.dist(center, v) for v in vertices)],
                       "vertices": vertices, "triangles": triangles})
    # shortcut: pieces switch off at once. Baked surfaces take their alpha from the vertex color,
    # so a gradual fade needs a texture factor stage after the lightmap in the draw adapter.
    return {"fade": {"reach": 0.0, "rate": 1.0, "pieces": pieces}}


def build_manifest(code: str, name: Optional[str], bounds) -> Dict[str, object]:
    """The stage.json the custom stage runtime reads (docs/stages.md, section 2.1)."""
    meta = DOA4_STAGE_META.get(code, {})
    lighting = dict(meta.get("lighting", _DEFAULT_LIGHTING), fog={"mode": 0})
    outline = ARENAS.get(code, ARENAS["AQU"])
    manifest = {
        "name": name or meta.get("name", f"DOA4 {code}"),
        "source": {"game": "doa4", "stage": code},
        "sfx_bank_stage_id": meta.get("sfx_bank_stage_id", 18),
        "thumbnail_stage_id": meta.get("thumbnail_stage_id", 18),
        "shadow_intensity": 0.25,
        "lighting": lighting,
        "models": [{"model_index": i} for i in range(len(bounds))],
        "areas": [{
            "subarea_index": 0, "grid_w": 83, "grid_h": 83, "cell_size": 0.25, "height_scale": 1024.0, "base_y": 0.0,
            "min_x": -10.25, "min_z": -10.25, "max_x": 10.25, "max_z": 10.25, "wall_count": len(outline), "allow_fall": False,
        }],
    }
    if meta.get("fade_walls"):
        manifest["effects"] = _fade_effects(bounds, outline)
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
    finally:
        fs.close()

    xpr, stats = convert_xpr2_to_doa2u_xpr0(tp_buf, stage_code=code)
    outline = ARENAS.get(code, ARENAS["AQU"])
    out_dir.mkdir(parents=True, exist_ok=True)
    (out_dir / "stage.xpr").write_bytes(xpr)
    (out_dir / "collision.bin").write_bytes(build_flat_doa2u_heightmap(outline))
    manifest = build_manifest(code, name, stats["bounds"])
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
