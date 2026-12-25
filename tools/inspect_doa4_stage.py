# SPDX-License-Identifier: GPL-3.0-or-later
"""Inspect Dead or Alive 4 (Xbox 360) stage containers and map them to DOA2U.

Supports reading directly from a DOA4 XGD2 ISO (via tools/disc_source.py) or
from extracted stage_<CODE>.tp / s<CODE>_dat.bin files on disk.
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from dataclasses import asdict, dataclass, field
from pathlib import Path
from typing import Callable, Dict, List, Optional, Tuple

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

from disc_source import Xdvdfs  # noqa: E402


# Xbox 360 GPUTEXTUREFORMAT codes observed in DOA4 stage TX2D descriptors.
X360_GPU_TEXTURE_FORMATS: Dict[int, str] = {
    0x02: "GPUTEXTUREFORMAT_8",
    0x06: "GPUTEXTUREFORMAT_8_8_8_8",
    0x12: "GPUTEXTUREFORMAT_DXT1",
    0x13: "GPUTEXTUREFORMAT_DXT2_3",
    0x14: "GPUTEXTUREFORMAT_DXT4_5",
    0x1A: "GPUTEXTUREFORMAT_16_16_16_16_FLOAT",
    0x31: "GPUTEXTUREFORMAT_DXN",
    0x33: "GPUTEXTUREFORMAT_DXT3A",
    0x34: "GPUTEXTUREFORMAT_DXT5A",
    0x35: "GPUTEXTUREFORMAT_CTX1",
}

# Xbox 360 D3DDECLTYPE values (low 32-bit packed descriptor) observed in DOA4 GeoDecl.
X360_DECL_TYPES: Dict[int, Tuple[str, int]] = {
    0x002C83A4: ("FLOAT1", 4),
    0x002C23A5: ("FLOAT2", 8),
    0x002A23B9: ("FLOAT3", 12),
    0x001A23A6: ("FLOAT4", 16),
    0x00182886: ("D3DCOLOR/UBYTE4N", 4),
    0x001A2286: ("UBYTE4", 4),
    0x001A2086: ("UBYTE4N", 4),
    0x002C2359: ("SHORT2", 4),
    0x001A235A: ("SHORT4", 8),
    0x002C2159: ("SHORT2N", 4),
    0x001A215A: ("SHORT4N", 8),
    0x002C2059: ("USHORT2N", 4),
    0x001A205A: ("USHORT4N", 8),
    0x002A2287: ("UDEC3", 4),
    0x002A2187: ("DEC3N", 4),
    0x002A2190: ("HENDEC3N", 4),
    0x002C235F: ("FLOAT16_2", 4),
    0x001A2360: ("FLOAT16_4", 8),
}

X360_DECL_USAGES: Dict[int, str] = {
    0: "POSITION",
    1: "BLENDWEIGHT",
    2: "BLENDINDICES",
    3: "NORMAL",
    4: "PSIZE",
    5: "TEXCOORD",
    6: "TANGENT",
    7: "BINORMAL",
    8: "TESSFACTOR",
    10: "COLOR",
    11: "FOG",
    12: "DEPTH",
    13: "SAMPLE",
}

# DOA2U conversion notes per Xbox 360 texture format.
DOA2U_TEXTURE_TARGETS: Dict[str, str] = {
    "GPUTEXTUREFORMAT_DXT1": "D3DFMT_DXT1 (untile + endian16 swap)",
    "GPUTEXTUREFORMAT_DXT2_3": "D3DFMT_DXT3 (untile + endian16 swap)",
    "GPUTEXTUREFORMAT_DXT4_5": "D3DFMT_DXT5 (untile + endian16 swap)",
    "GPUTEXTUREFORMAT_8_8_8_8": "D3DFMT_A8R8G8B8 (untile + endian32 swap)",
    "GPUTEXTUREFORMAT_DXN": "Transcode BC5/DXN -> D3DFMT_DXT5 or A8R8G8B8 (normal map)",
    "GPUTEXTUREFORMAT_DXT5A": "Transcode BC4/DXT5A -> D3DFMT_A8 or DXT5",
}


@dataclass
class AfsEntry:
    index: int
    name: str
    offset: int
    size: int


@dataclass
class VertexElement:
    stream: int
    offset: int
    raw_type: int
    type_name: str
    method: int
    usage: int
    usage_name: str
    usage_index: int


@dataclass
class GeoDeclInfo:
    offset_in_mdl: int
    size: int
    stream_ref: int
    index_buffer: int
    vertex_buffer: int
    index_count: int
    element_count: int
    vertex_count: int
    texcoord_count: int
    vertex_stride: int
    elements: List[VertexElement] = field(default_factory=list)


@dataclass
class ObjGeoInfo:
    index: int
    offset_in_mdl: int
    size: int
    geodecls: List[GeoDeclInfo] = field(default_factory=list)


@dataclass
class ObjMaterialSummary:
    index: int
    offset_in_mdl: int
    size: int
    material_count: int
    bounds_floats: List[float] = field(default_factory=list)


@dataclass
class TextureInfo:
    index: int
    name: str
    format_code: int
    format_name: str
    width: int
    height: int
    mip_levels: int
    mip_offset: int
    tiled: bool
    endian: int
    data_offset: int


@dataclass
class BufferInfo:
    index: int
    name: str
    data_offset: int
    size_bytes: int


@dataclass
class Xpr2StageInfo:
    header_size: int
    data_size: int
    data_base: int
    resource_count: int
    user_counts: List[int]
    obj_geos: List[ObjGeoInfo]
    obj_infos: List[ObjMaterialSummary]
    hierarchy_nodes: int
    textures: List[TextureInfo]
    vertex_buffers: List[BufferInfo]
    index_buffers: List[BufferInfo]


@dataclass
class StageDatInfo:
    size_bytes: int
    header_magic_u32: int
    layout_kind: str
    offsets: List[int]
    heightmap_sub_offsets: List[int]
    has_pvx: bool
    has_multi_cloth: bool
    doa2u_heightmap_compatible: bool


def parse_afs_directory(read_fn: Callable[[int, int], bytes]) -> List[AfsEntry]:
    """Parse an AFS archive directory using a random-access reader(offset, length)."""
    head = read_fn(0, 16)
    if len(head) < 8 or head[:4] != b"AFS\x00":
        raise ValueError("Not a valid AFS archive")
    count = struct.unpack_from("<I", head, 4)[0]
    table_bytes = read_fn(8, (count + 1) * 8)
    entries_raw = [struct.unpack_from("<II", table_bytes, i * 8) for i in range(count)]
    dir_off, dir_sz = struct.unpack_from("<II", table_bytes, count * 8)
    names: List[str] = []
    if dir_off != 0 and dir_sz >= count * 48:
        dir_buf = read_fn(dir_off, dir_sz)
        for i in range(count):
            raw_name = dir_buf[i * 48 : i * 48 + 32]
            names.append(raw_name.split(b"\x00", 1)[0].decode("ascii", "replace"))
    else:
        names = [f"entry_{i:04d}.bin" for i in range(count)]
    return [
        AfsEntry(index=i, name=names[i], offset=entries_raw[i][0], size=entries_raw[i][1])
        for i in range(count)
    ]


def _parse_geodecl(mdl_geo: bytes, gd_off: int) -> List[GeoDeclInfo]:
    if gd_off + 0x30 > len(mdl_geo) or mdl_geo[gd_off : gd_off + 8] != b"GeoDecl\x00":
        raise ValueError(f"Expected GeoDecl magic at 0x{gd_off:X}")
    gd_size, sub_count = struct.unpack_from(">II", mdl_geo, gd_off + 0x10)
    child_table_off = struct.unpack_from(">I", mdl_geo, gd_off + 0x20)[0]
    gd_end = min(len(mdl_geo), gd_off + gd_size)
    out: List[GeoDeclInfo] = []

    for s in range(max(1, sub_count)):
        off_pos = gd_off + child_table_off + s * 4
        if off_pos + 4 > gd_end:
            break
        sub_off = struct.unpack_from(">I", mdl_geo, off_pos)[0]
        abs_sub = gd_off + sub_off
        if abs_sub + 0x30 > gd_end:
            continue

        decl_size, stream_ref, index_buffer, index_count, element_count, vertex_count, texcoord_count = (
            struct.unpack_from(">7I", mdl_geo, abs_sub)
        )

        elements: List[VertexElement] = []
        vertex_buffer = vertex_stride = 0
        elem_cursor = abs_sub + 0x30
        sub_end = min(gd_end, abs_sub + max(decl_size + 0x10, 0x70))
        while elem_cursor + 12 <= sub_end:
            stream, offset, raw_type, method, usage, usage_idx, _pad = struct.unpack_from(
                ">HHIBBBB", mdl_geo, elem_cursor
            )
            elem_cursor += 12
            if stream == 0x00FF or raw_type == 0xFFFFFFFF:
                # The stream descriptor after D3DDECL_END is 16-byte aligned.
                elem_cursor = (elem_cursor + 15) & ~15
                if elem_cursor + 8 <= sub_end:
                    vertex_buffer, vertex_stride = struct.unpack_from(">II", mdl_geo, elem_cursor)
                break
            type_name = X360_DECL_TYPES.get(raw_type, (f"0x{raw_type:08X}", 0))[0]
            usage_name = X360_DECL_USAGES.get(usage, f"USAGE_{usage}")
            elements.append(
                VertexElement(
                    stream=stream,
                    offset=offset,
                    raw_type=raw_type,
                    type_name=type_name,
                    method=method,
                    usage=usage,
                    usage_name=usage_name,
                    usage_index=usage_idx,
                )
            )

        out.append(
            GeoDeclInfo(
                offset_in_mdl=abs_sub,
                size=decl_size,
                stream_ref=stream_ref,
                index_buffer=index_buffer,
                vertex_buffer=vertex_buffer,
                index_count=index_count,
                element_count=element_count,
                vertex_count=vertex_count,
                texcoord_count=texcoord_count,
                vertex_stride=vertex_stride,
                elements=elements,
            )
        )
    return out


def _parse_mdl_geo(chunk: bytes) -> List[ObjGeoInfo]:
    if len(chunk) < 0x30 or chunk[:8] != b"MdlGeo\x00\x00":
        return []
    obj_count = struct.unpack_from(">I", chunk, 0x14)[0]
    table_off = struct.unpack_from(">I", chunk, 0x20)[0]
    objs: List[ObjGeoInfo] = []
    for i in range(obj_count):
        if table_off + (i + 1) * 4 > len(chunk):
            break
        obj_off = struct.unpack_from(">I", chunk, table_off + i * 4)[0]
        if obj_off + 0x30 > len(chunk) or chunk[obj_off : obj_off + 8] != b"ObjGeo\x00\x00":
            continue
        obj_size = struct.unpack_from(">I", chunk, obj_off + 0x10)[0]
        gd_table_off = struct.unpack_from(">I", chunk, obj_off + 0x20)[0]
        geodecls: List[GeoDeclInfo] = []
        obj_end = min(len(chunk), obj_off + obj_size)
        cursor = obj_off + gd_table_off
        while cursor < obj_end:
            pos = chunk.find(b"GeoDecl\x00", cursor, obj_end)
            if pos < 0:
                break
            try:
                geodecls.extend(_parse_geodecl(chunk, pos))
            except ValueError:
                pass
            cursor = pos + 8
        objs.append(ObjGeoInfo(index=i, offset_in_mdl=obj_off, size=obj_size, geodecls=geodecls))
    return objs


def _parse_mdl_info(chunk: bytes) -> List[ObjMaterialSummary]:
    if len(chunk) < 0x30 or chunk[:8] != b"MdlInfo\x00":
        return []
    obj_count = struct.unpack_from(">I", chunk, 0x14)[0]
    table_off = struct.unpack_from(">I", chunk, 0x20)[0]
    out: List[ObjMaterialSummary] = []
    for i in range(obj_count):
        if table_off + (i + 1) * 4 > len(chunk):
            break
        obj_off = struct.unpack_from(">I", chunk, table_off + i * 4)[0]
        if obj_off + 0x90 > len(chunk) or chunk[obj_off : obj_off + 8] != b"ObjInfo\x00":
            continue
        obj_size = struct.unpack_from(">I", chunk, obj_off + 0x10)[0]
        mat_count = struct.unpack_from(">I", chunk, obj_off + 0x14)[0]
        bounds = list(struct.unpack_from(">4f", chunk, obj_off + 0x80))
        out.append(
            ObjMaterialSummary(
                index=i,
                offset_in_mdl=obj_off,
                size=obj_size,
                material_count=mat_count,
                bounds_floats=[round(v, 3) for v in bounds],
            )
        )
    return out


def _parse_hie(chunk: bytes) -> int:
    if len(chunk) < 0x30 or chunk[:8] != b"Hie\x00\x00\x00\x00\x00":
        return 0
    return struct.unpack_from(">I", chunk, 0x14)[0]


def parse_xpr2(buf: bytes) -> Xpr2StageInfo:
    """Parse a DOA4 Xbox 360 XPR2 stage package (stage_<CODE>.tp)."""
    if len(buf) < 16 or buf[:4] != b"XPR2":
        raise ValueError("Not a valid XPR2 file")
    _, hdr_sz, data_sz, res_cnt = struct.unpack_from(">4sIII", buf, 0)
    data_base = 12 + hdr_sz

    user_chunks: List[bytes] = []
    textures: List[TextureInfo] = []
    vbufs: List[BufferInfo] = []
    ibufs: List[BufferInfo] = []

    for i in range(res_cnt):
        rtype_b, roff, rsz, noff = struct.unpack_from(">4sIII", buf, 16 + i * 16)
        rtype = rtype_b.decode("ascii", "replace")
        abs_off = 12 + roff
        name_start = 12 + noff
        name_end = buf.find(b"\x00", name_start)
        name = buf[name_start:name_end].decode("ascii", "replace") if name_end >= 0 else ""

        if rtype == "USER":
            user_chunks.append(buf[abs_off : abs_off + rsz])
        elif rtype == "TX2D" and abs_off + 40 <= len(buf):
            d = struct.unpack_from(">10I", buf, abs_off)
            tiled = bool((d[4] >> 31) & 1)
            fmt_code = d[5] & 0x3F
            endian = (d[5] >> 6) & 0x3
            addr = d[5] & 0xFFFFF000
            width = (d[6] & 0x1FFF) + 1
            height = ((d[6] >> 13) & 0x1FFF) + 1
            mip_max = (d[8] >> 6) & 0xF
            textures.append(
                TextureInfo(
                    index=len(textures),
                    name=name,
                    format_code=fmt_code,
                    format_name=X360_GPU_TEXTURE_FORMATS.get(fmt_code, f"FMT_0x{fmt_code:02X}"),
                    width=width,
                    height=height,
                    mip_levels=mip_max + 1,
                    mip_offset=d[9] & 0xFFFFF000,
                    tiled=tiled,
                    endian=endian,
                    data_offset=addr,
                )
            )
        elif rtype == "VBUF" and abs_off + 20 <= len(buf):
            d = struct.unpack_from(">5I", buf, abs_off)
            vbufs.append(
                BufferInfo(
                    index=len(vbufs),
                    name=name,
                    data_offset=d[3] & ~3,
                    size_bytes=(d[4] & 0x00FFFFFF) * 4,
                )
            )
        elif rtype == "IBUF" and abs_off + 20 <= len(buf):
            d = struct.unpack_from(">5I", buf, abs_off)
            ibufs.append(
                BufferInfo(
                    index=len(ibufs),
                    name=name,
                    data_offset=d[3],
                    size_bytes=d[4],
                )
            )

    user_counts: List[int] = []
    if len(user_chunks) >= 1 and len(user_chunks[0]) >= 4:
        user_counts = list(struct.unpack_from(f">{len(user_chunks[0]) // 4}I", user_chunks[0], 0))

    obj_geos = _parse_mdl_geo(user_chunks[1]) if len(user_chunks) >= 2 else []
    obj_infos = _parse_mdl_info(user_chunks[2]) if len(user_chunks) >= 3 else []
    hie_nodes = _parse_hie(user_chunks[3]) if len(user_chunks) >= 4 else 0

    return Xpr2StageInfo(
        header_size=hdr_sz,
        data_size=data_sz,
        data_base=data_base,
        resource_count=res_cnt,
        user_counts=user_counts,
        obj_geos=obj_geos,
        obj_infos=obj_infos,
        hierarchy_nodes=hie_nodes,
        textures=textures,
        vertex_buffers=vbufs,
        index_buffers=ibufs,
    )


def parse_stage_dat(buf: bytes) -> StageDatInfo:
    """Parse a DOA4 big-endian s<CODE>_dat.bin collision/heightmap file."""
    if len(buf) < 16:
        raise ValueError("s*_dat.bin too small")
    first_words = list(struct.unpack_from(">4I", buf, 0))
    first = first_words[0]

    sub_offsets: List[int] = []
    layout_kind = f"special_0x{first:x}"
    doa2u_compat = False

    if first == 0x10 and len(buf) >= 0x28:
        sub_offsets = list(struct.unpack_from(">6I", buf, 0x10))
        if sub_offsets[0] == 0x18:
            layout_kind = "doa2u_0x18_heightmap"
            doa2u_compat = True
        elif sub_offsets[0] == 0x28:
            layout_kind = "doa4_0x28_extended_heightmap"
    elif first == 0x18 and len(buf) >= 0x18:
        sub_offsets = list(struct.unpack_from(">6I", buf, 0))
        layout_kind = "doa2u_0x18_heightmap_direct"
        doa2u_compat = True
    elif first == 0x28 and len(buf) >= 0x28:
        sub_offsets = list(struct.unpack_from(">10I", buf, 0))
        layout_kind = "doa4_0x28_extended_heightmap_direct"

    return StageDatInfo(
        size_bytes=len(buf),
        header_magic_u32=first,
        layout_kind=layout_kind,
        offsets=first_words,
        heightmap_sub_offsets=sub_offsets,
        has_pvx=(b"\x00XVP" in buf or b"PVX\x00" in buf),
        has_multi_cloth=(b"MULTI_CLOTH" in buf),
        doa2u_heightmap_compatible=doa2u_compat,
    )


def build_doa2u_mapping(xpr2: Xpr2StageInfo, dat: Optional[StageDatInfo] = None) -> Dict[str, object]:
    """Summarize what is needed to convert this DOA4 stage into DOA2U XPR0 + s*_dat.bin."""
    tex_formats: Dict[str, int] = {}
    for t in xpr2.textures:
        tex_formats[t.format_name] = tex_formats.get(t.format_name, 0) + 1

    decl_types: Dict[str, int] = {}
    total_verts = 0
    total_indices = 0
    total_geodecls = 0
    for obj in xpr2.obj_geos:
        for gd in obj.geodecls:
            total_geodecls += 1
            total_verts += gd.vertex_count
            total_indices += gd.index_count
            for el in gd.elements:
                decl_types[el.type_name] = decl_types.get(el.type_name, 0) + 1

    return {
        "doa2u_mdl_objects": len(xpr2.obj_geos),
        "doa2u_submeshes": total_geodecls,
        "total_vertices": total_verts,
        "total_indices": total_indices,
        "vertex_buffers": len(xpr2.vertex_buffers),
        "index_buffers": len(xpr2.index_buffers),
        "textures": len(xpr2.textures),
        "hierarchy_nodes": xpr2.hierarchy_nodes,
        "vertex_element_types": decl_types,
        "texture_conversions": {
            fmt: {
                "count": cnt,
                "target": DOA2U_TEXTURE_TARGETS.get(fmt, "Manual decode -> D3DFMT_A8R8G8B8"),
            }
            for fmt, cnt in sorted(tex_formats.items())
        },
        "heightmap_status": (
            "0x18_layout_requires_stage_bounds"
            if (dat and dat.doa2u_heightmap_compatible)
            else ("needs_0x28_downgrade" if (dat and "0x28" in dat.layout_kind) else "unknown_or_missing")
        ),
    }


def list_iso_stages(iso_path: str) -> List[Dict[str, object]]:
    """Catalog all stage_<CODE>.tp[r] / s<CODE>_dat.bin pairs inside DOA4 stg.afs."""
    fs = Xdvdfs(iso_path)
    try:
        entries = parse_afs_directory(lambda off, length: fs.read_at("stg.afs", off, length))
        by_name = {e.name.upper(): e for e in entries}
        stages: List[Dict[str, object]] = []
        for e in entries:
            lower_name = e.name.lower()
            if lower_name.startswith("stage_") and (lower_name.endswith(".tp") or lower_name.endswith(".tpr")):
                ext_len = len(".tpr") if lower_name.endswith(".tpr") else len(".tp")
                code = e.name[len("stage_") : -ext_len]
                dat_name = f"s{code}_dat.bin"
                dat_entry = by_name.get(dat_name.upper())
                dat_kind = "missing"
                if dat_entry is not None:
                    dat_head = fs.read_at("stg.afs", dat_entry.offset, min(dat_entry.size, 64))
                    dat_kind = parse_stage_dat(dat_head).layout_kind
                stages.append(
                    {
                        "code": code,
                        "tp_name": e.name,
                        "tp_size": e.size,
                        "dat_name": dat_entry.name if dat_entry else None,
                        "dat_size": dat_entry.size if dat_entry else 0,
                        "dat_layout": dat_kind,
                    }
                )
        return stages
    finally:
        fs.close()


def inspect_iso_stage(iso_path: str, stage_code: str) -> Dict[str, object]:
    """Extract and inspect one stage pair from a DOA4 ISO."""
    fs = Xdvdfs(iso_path)
    try:
        entries = parse_afs_directory(lambda off, length: fs.read_at("stg.afs", off, length))
        by_name = {e.name.upper(): e for e in entries}
        code = stage_code.upper()
        tp_entry = by_name.get(f"STAGE_{code}.TP") or by_name.get(f"STAGE_{code}.TPR")
        if tp_entry is None:
            raise KeyError(f"Stage {code!r} not found in stg.afs")
        tp_buf = fs.read_at("stg.afs", tp_entry.offset, tp_entry.size)
        xpr2 = parse_xpr2(tp_buf)

        dat_entry = by_name.get(f"S{code}_DAT.BIN")
        dat_info = None
        if dat_entry is not None:
            dat_buf = fs.read_at("stg.afs", dat_entry.offset, dat_entry.size)
            dat_info = parse_stage_dat(dat_buf)

        return {
            "stage": code,
            "tp_name": tp_entry.name,
            "tp_size": tp_entry.size,
            "xpr2": asdict(xpr2),
            "dat": asdict(dat_info) if dat_info else None,
            "doa2u_mapping": build_doa2u_mapping(xpr2, dat_info),
        }
    finally:
        fs.close()


def _format_summary(report: Dict[str, object]) -> str:
    m = report["doa2u_mapping"]
    x = report["xpr2"]
    lines = [
        f"Stage {report['stage']} ({report['tp_name']}, {report['tp_size']:,} bytes)",
        f"  XPR2: hdr=0x{x['header_size']:X}, data=0x{x['data_size']:X}, resources={x['resource_count']}",
        f"  Geometry: {m['doa2u_mdl_objects']} ObjGeo, {m['doa2u_submeshes']} GeoDecl, "
        f"{m['total_vertices']:,} verts, {m['total_indices']:,} indices",
        f"  Buffers: {m['vertex_buffers']} VBUF, {m['index_buffers']} IBUF, {m['textures']} TX2D, "
        f"{m['hierarchy_nodes']} Hie nodes",
        f"  Vertex elements: {m['vertex_element_types']}",
        "  Texture conversion plan:",
    ]
    for fmt, info in m["texture_conversions"].items():
        lines.append(f"    - {fmt}: {info['count']} -> {info['target']}")
    if report["dat"] is not None:
        d = report["dat"]
        lines.append(
            f"  Heightmap/dat: {d['layout_kind']} ({d['size_bytes']:,} bytes, "
            f"DOA2U header layout={d['doa2u_heightmap_compatible']}, "
            f"PVX={d['has_pvx']}, MULTI_CLOTH={d['has_multi_cloth']})"
        )
    lines.append(f"  DOA2U heightmap status: {m['heightmap_status']}")
    return "\n".join(lines)


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Inspect DOA4 Xbox 360 stage assets and map to DOA2U.")
    parser.add_argument("source", help="Path to DOA4 ISO or extracted stage_<CODE>.tp file")
    parser.add_argument("--list", action="store_true", help="List all stage pairs in stg.afs (ISO only)")
    parser.add_argument("--stage", help="Stage code to inspect inside ISO (e.g. AQU, POL, KYR)")
    parser.add_argument("--dat", help="Optional companion s<CODE>_dat.bin when inspecting a standalone .tp file")
    parser.add_argument("--json", action="store_true", help="Emit JSON output")
    args = parser.parse_args(argv)

    src = Path(args.source)
    if args.list:
        stages = list_iso_stages(str(src))
        if args.json:
            print(json.dumps(stages, indent=2))
        else:
            for s in stages:
                print(
                    f"{s['code']:<4}  {s['tp_name']:<14} {s['tp_size']:>10,} B   "
                    f"{(s['dat_name'] or '-'):<14} {s['dat_size']:>7,} B   {s['dat_layout']}"
                )
        return 0

    if src.suffix.lower() == ".iso":
        if not args.stage:
            parser.error("--stage <CODE> is required when inspecting an ISO without --list")
        report = inspect_iso_stage(str(src), args.stage)
    else:
        tp_buf = src.read_bytes()
        xpr2 = parse_xpr2(tp_buf)
        dat_info = parse_stage_dat(Path(args.dat).read_bytes()) if args.dat else None
        report = {
            "stage": src.stem,
            "tp_name": src.name,
            "tp_size": len(tp_buf),
            "xpr2": asdict(xpr2),
            "dat": asdict(dat_info) if dat_info else None,
            "doa2u_mapping": build_doa2u_mapping(xpr2, dat_info),
        }

    if args.json:
        print(json.dumps(report, indent=2))
    else:
        print(_format_summary(report))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
