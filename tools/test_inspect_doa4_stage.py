# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/inspect_doa4_stage.py using synthetic XPR2/AFS/dat fixtures."""

from __future__ import annotations

import struct
import sys
import unittest
from pathlib import Path

_TOOLS_DIR = Path(__file__).resolve().parent
if str(_TOOLS_DIR) not in sys.path:
    sys.path.insert(0, str(_TOOLS_DIR))

import inspect_doa4_stage as mod  # noqa: E402


def _make_synthetic_xpr2(*, floor: bool = False, lightmap: bool = False) -> bytes:
    """Build a minimal valid big-endian XPR2 with 4 USER chunks, 1 TX2D, 1 VBUF, 1 IBUF."""
    # USER[0]: counts
    user0 = struct.pack(">12I", 7, 4, 1, 4, 1, 5, 1, 6, 1, 2, 3, 16)

    # USER[1]: MdlGeo -> 1 ObjGeo -> 1 GeoDecl with FLOAT3 + DEC3N + FLOAT16_2, stride 20
    geodecl = bytearray(0xB0)
    geodecl[0:8] = b"GeoDecl\x00"
    struct.pack_into(">7I", geodecl, 0x08, 0xFF000100, 0x30, 0xB0, 1, 1, 0, 0x30)
    struct.pack_into(">I", geodecl, 0x30, 0x40)
    struct.pack_into(">7I", geodecl, 0x40, 0x60, 1, 0, 128, 4, 64, 1)
    # 3 D3DVERTEXELEMENT9 entries + D3DDECL_END + stride 20
    struct.pack_into(">HHIBBBB", geodecl, 0x70, 0, 0x00, 0x002A23B9, 0, 0, 0, 0)
    struct.pack_into(">HHIBBBB", geodecl, 0x7C, 0, 0x0C, 0x002A2187, 0, 3, 0, 0)
    struct.pack_into(">HHIBBBB", geodecl, 0x88, 0, 0x10, 0x002C235F, 0, 5, 0, 0)
    struct.pack_into(">HHIBBBB", geodecl, 0x94, 0x00FF, 0x0000, 0xFFFFFFFF, 0, 0, 0, 0)
    struct.pack_into(">II", geodecl, 0xA0, 0, 0x14)

    material = bytearray(0xC0)
    struct.pack_into(">4I", material, 0x10, 0, 3, 2 if floor else 1, 0x40)
    if floor:
        # Slot zero has an invalid texture. Only slot one and TEXCOORD1 can draw.
        struct.pack_into(">I", material, 0x30, 35)
        struct.pack_into(">I", material, 0x48, 0xFFFFFFFF)
        geodecl[0x88 + 10] = 1
    if lightmap:
        # Two textures with different UVs, plus a packed vertex color.
        material.extend(bytes(0x40))
        struct.pack_into(">I", material, 0x18, 3 if floor else 2)
        struct.pack_into(">I", material, 0x30, 35 if floor else 29)
        struct.pack_into(">I", material, 0xC8 if floor else 0x88, 1)
        geodecl.extend(bytes(0x10))
        struct.pack_into(">I", geodecl, 0x10, len(geodecl))
        struct.pack_into(">7I", geodecl, 0x40, 0x70, 1, 0, 128, 5, 64, 2)
        struct.pack_into(">HHIBBBB", geodecl, 0x7C, 0, 12, 0x00182886, 0, 10, 0, 0)
        struct.pack_into(">HHIBBBB", geodecl, 0x94, 0, 20, 0x002C235F, 0, 5, 2 if floor else 1, 0)
        struct.pack_into(">HHIBBBB", geodecl, 0xA0, 0xFF, 0, 0xFFFFFFFF, 0, 0, 0, 0)
        struct.pack_into(">II", geodecl, 0xB0, 0, 24)
    obj_geo = bytearray(0x50 + len(material) + len(geodecl))
    obj_geo[0:8] = b"ObjGeo\x00\x00"
    struct.pack_into(">7I", obj_geo, 0x08, 0xFF000100, 0x30, len(obj_geo), 1, 1, 0, 0x40)
    struct.pack_into(">I", obj_geo, 0x40, 0x50)
    obj_geo[0x50:] = material + geodecl

    mdl_geo = bytearray(0x40 + len(obj_geo))
    mdl_geo[0:8] = b"MdlGeo\x00\x00"
    struct.pack_into(">7I", mdl_geo, 0x08, 0xFF000100, 0x30, len(mdl_geo), 1, 1, 0, 0x30)
    struct.pack_into(">I", mdl_geo, 0x30, 0x40)
    mdl_geo[0x40:] = obj_geo

    # USER[2]: MdlInfo -> 1 ObjInfo
    obj_info = bytearray(0xA0)
    obj_info[0:8] = b"ObjInfo\x00"
    struct.pack_into(">7I", obj_info, 0x08, 0xFF000100, 0x30, len(obj_info), 2, 2, 0, 0x90)
    struct.pack_into(">4f", obj_info, 0x80, 10.0, 20.0, 30.0, 1.0)

    mdl_info = bytearray(0x40 + len(obj_info))
    mdl_info[0:8] = b"MdlInfo\x00"
    struct.pack_into(">7I", mdl_info, 0x08, 0xFF000100, 0x30, len(mdl_info), 1, 1, 0, 0x30)
    struct.pack_into(">I", mdl_info, 0x30, 0x40)
    mdl_info[0x40:] = obj_info

    # USER[3]: Hie (3 nodes)
    hie = bytearray(0x40)
    hie[0:8] = b"Hie\x00\x00\x00\x00\x00"
    struct.pack_into(">7I", hie, 0x08, 0xFF000100, 0x30, len(hie), 3, 3, 0, 0x30)

    # TX2D (512x256 DXT5, 4 mips, tiled, endian=1, data_offset=0x2000)
    tx2d = struct.pack(
        ">10I",
        0, 0, 0, 0,
        0x80000000,
        0x00002000 | (1 << 6) | 0x14,
        (511 & 0x1FFF) | ((255 & 0x1FFF) << 13),
        0,
        3 << 6,
        0,
    )
    if floor:
        # Black DXT1 base, first mip at 0x18000.
        tx2d = bytearray(tx2d)
        struct.pack_into(">I", tx2d, 0x14, 0x6000 | (1 << 6) | 0x12)
        struct.pack_into(">I", tx2d, 0x20, 1 << 6)
        struct.pack_into(">I", tx2d, 0x24, 0x18000)
    # VBUF (offset 0x4000, 2560 bytes = 640 dwords)
    vbuf = struct.pack(">5I", 0, 0, 0, 0x4000, 640)
    # IBUF (offset 0x5000, 384 bytes)
    ibuf = struct.pack(">5I", 0, 0, 0, 0x5000, 384)

    resources = [
        (b"USER", b"", bytes(user0)),
        (b"USER", b"", bytes(mdl_geo)),
        (b"USER", b"", bytes(mdl_info)),
        (b"USER", b"", bytes(hie)),
        (b"TX2D", b"tex0", tx2d),
        (b"VBUF", b"vb0", vbuf),
        (b"IBUF", b"ib0", ibuf),
    ]

    if lightmap:
        resources.insert(5, (b"TX2D", b"tex1", tx2d))

    # Layout after 12-byte XPR2 header:
    # +0..+4: res_cnt
    # +4..+4+16*N: resource entries
    # followed by names, then payloads
    res_cnt = len(resources)
    cursor = 4 + 16 * res_cnt
    name_offs = []
    name_blob = bytearray()
    for _, nm, _ in resources:
        name_offs.append(cursor + len(name_blob))
        name_blob.extend(nm + b"\x00")
    while (cursor + len(name_blob)) % 16 != 0:
        name_blob.append(0)

    payload_cursor = cursor + len(name_blob)
    payload_offs = []
    payload_blob = bytearray()
    for _, _, data in resources:
        payload_offs.append(payload_cursor + len(payload_blob))
        payload_blob.extend(data)

    hdr_body = bytearray()
    hdr_body.extend(struct.pack(">I", res_cnt))
    for i, (rt, _, data) in enumerate(resources):
        hdr_body.extend(struct.pack(">4sIII", rt, payload_offs[i], len(data), name_offs[i]))
    hdr_body.extend(name_blob)
    hdr_body.extend(payload_blob)

    header = struct.pack(">4sIII", b"XPR2", len(hdr_body), 0x22000, res_cnt)
    # Note: header already includes res_cnt at bytes 12..16, which is hdr_body[0:4]
    return header[:12] + bytes(hdr_body)


class TestInspectDoa4Stage(unittest.TestCase):
    def test_parse_synthetic_xpr2_and_mapping(self) -> None:
        buf = _make_synthetic_xpr2()
        info = mod.parse_xpr2(buf)

        self.assertEqual(info.resource_count, 7)
        self.assertEqual(len(info.obj_geos), 1)
        self.assertEqual(len(info.obj_geos[0].geodecls), 1)
        gd = info.obj_geos[0].geodecls[0]
        self.assertEqual(gd.index_count, 128)
        self.assertEqual(gd.element_count, len(gd.elements) + 1)
        self.assertEqual(gd.vertex_count, 64)
        self.assertEqual(gd.vertex_stride, 20)
        self.assertEqual([e.type_name for e in gd.elements], ["FLOAT3", "DEC3N", "FLOAT16_2"])
        self.assertEqual([e.usage_name for e in gd.elements], ["POSITION", "NORMAL", "TEXCOORD"])

        self.assertEqual(len(info.obj_infos), 1)
        self.assertEqual(info.obj_infos[0].material_count, 2)
        self.assertEqual(info.hierarchy_nodes, 3)

        self.assertEqual(len(info.textures), 1)
        t = info.textures[0]
        self.assertEqual((t.name, t.format_name, t.width, t.height, t.mip_levels, t.tiled),
                         ("tex0", "GPUTEXTUREFORMAT_DXT4_5", 512, 256, 4, True))

        self.assertEqual(info.vertex_buffers[0].size_bytes, 2560)
        self.assertEqual(info.index_buffers[0].size_bytes, 384)

        dat = mod.parse_stage_dat(struct.pack(">10I", 0x10, 0, 0, 0, 0x18, 0x100, 0x200, 0x300, 0, 0))
        self.assertTrue(dat.doa2u_heightmap_compatible)
        self.assertEqual(dat.layout_kind, "doa2u_0x18_heightmap")

        mapping = mod.build_doa2u_mapping(info, dat)
        self.assertEqual(mapping["heightmap_status"], "0x18_layout_requires_stage_bounds")
        self.assertEqual(mapping["doa2u_mdl_objects"], 1)
        self.assertEqual(mapping["total_vertices"], 64)
        self.assertEqual(mapping["total_indices"], 128)

    def test_parse_extended_0x28_dat(self) -> None:
        buf = struct.pack(">10I", 0x10, 0x40, 0x80, 0, 0x28, 0x100, 0x200, 0x300, 0, 0) + b"\x00XVP0010MULTI_CLOTH"
        dat = mod.parse_stage_dat(buf)
        self.assertFalse(dat.doa2u_heightmap_compatible)
        self.assertEqual(dat.layout_kind, "doa4_0x28_extended_heightmap")
        self.assertTrue(dat.has_pvx)
        self.assertTrue(dat.has_multi_cloth)

    def test_parse_afs_directory(self) -> None:
        buf = bytearray(256)
        buf[0:4] = b"AFS\x00"
        struct.pack_into("<I", buf, 4, 1)
        struct.pack_into("<II", buf, 8, 128, 16)
        struct.pack_into("<II", buf, 16, 64, 48)
        buf[64:76] = b"stage_AQU.tp"
        entries = mod.parse_afs_directory(lambda off, length: bytes(buf[off : off + length]))
        self.assertEqual(len(entries), 1)
        self.assertEqual((entries[0].name, entries[0].offset, entries[0].size), ("stage_AQU.tp", 128, 16))


if __name__ == "__main__":
    unittest.main()
