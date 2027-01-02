# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the DOA5 costume reader and converter, on made-up data only."""
from pathlib import Path
import struct
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock
import zlib

try:
    import numpy as np
except ImportError:
    np = None

if np is not None:
    import costume_doa5
    import costume_doa5_data as data
    import costume_materials
    from costume_doa4_rig import PARENT

BASE, SECTION = 0x400000, 0x1000


def scramble(plain, key):
    """The inverse of data.unpack: 0x4000-byte blocks, the second kind stored as it is."""
    blocks = b""
    for at in range(0, len(plain), 0x4000):
        part = plain[at:at + 0x4000]
        packed = zlib.compress(part)
        word = len(packed) | 0x8000 if at == 0 else len(part)
        part = packed if at == 0 else part
        if len(part) > 0x7FFF:
            raise ValueError("block too long")
        block = struct.pack("<I", word) + part
        blocks += block + bytes(-len(block) % 16)
    n = len(plain)
    word = (n + 999) * 7 // 11 + n % 17 + 0x1AC
    short = [b for b in word.to_bytes(4, "big") if b]
    out = bytearray(blocks)
    for i, b in enumerate(out):
        k = key[i % len(key)] ^ short[i % len(short)]
        out[i] = b if b in (0, k) else b ^ k
    return struct.pack("<I", n) + bytes(out)


def write_archive(folder, name, entries):
    head = 32 + 32 * len(entries)
    rows, body = b"", b""
    for _, blob in entries:
        rows += struct.pack("<4Q", head + len(body), len(blob), len(blob), 0)
        body += blob
    (folder / f"{name}.lnk").write_bytes(struct.pack("<2I3Q", 1, 0, len(entries), 0, 0x800) + rows + body)
    names = b"\0".join([b"folder", *(b"/" + n.encode() for n, _ in entries)]) + b"\0"
    (folder / f"{name}.bin").write_bytes(b"LFMO" + bytes(16) + struct.pack("<I", 0x18) + names)


def write_exe(folder, key):
    """A 32-bit program whose one section holds the key, 1,200 resources and five characters."""
    image = bytearray()

    def put(blob):
        image.extend(bytes(-len(image) % 4))
        image.extend(blob)
        return BASE + SECTION + len(image) - len(blob)

    put(b"\0" * 8)
    put(b"x\0" + key + b"\0")
    archive = put(b"chara_test\0")
    kinds = {0: 25, 1: 26, 2: 8, 3: 17, 4: 18, 5: 19, 6: 20, 7: 25, 8: 26, 9: 8}
    names = [put(f"entry{i}\0".encode()) for i in range(1200)]
    put(bytes(-len(image) % 16))
    put(b"".join(struct.pack("<4I", n, kinds.get(i, 3), archive, 0xFFFFFFFF) for i, n in enumerate(names)))
    looks = put(struct.pack("<6I", 3, 4, 5, 6, 0, 0) + struct.pack("<6I", 0xFFFF, 0xFFFF, 5, 6, 0, 0))
    look_bodies = put(struct.pack("<6I", 3, 4, 5, 6, 0, 1))
    # Costume 1 is unused, costume 2's body is not installed, and costume 3 stores its body in its looks row.
    lists = [put(struct.pack("<7I", 0, 1, 2, 0xFFFF, 0xFFFF, looks, 0)
                 + struct.pack("<7I", 0xFFFF, 0xFFFF, 2, 0xFFFF, 0xFFFF, looks, 0)
                 + struct.pack("<7I", 7, 8, 9, 0xFFFF, 0xFFFF, 0, 0)
                 + struct.pack("<7I", 0xFFFF, 0xFFFF, 2, 0xFFFF, 0xFFFF, look_bodies, 0)) for _ in range(49)]
    put(b"".join(struct.pack("<9I", p, *[0xFFFF] * 8) for p in lists))
    header = bytearray(0x200)
    header[:2] = b"MZ"
    struct.pack_into("<I", header, 0x3C, 0x40)
    header[0x40:0x44] = b"PE\0\0"
    struct.pack_into("<HH12xH", header, 0x44, 0x14C, 1, 0xE0)
    struct.pack_into("<H", header, 0x58, 0x10B)
    struct.pack_into("<I", header, 0x58 + 28, BASE)
    struct.pack_into("<8s4I", header, 0x58 + 0xE0, b".rdata", len(image), SECTION, len(image), 0x200)
    (folder / "game.exe").write_bytes(header + image)


@unittest.skipIf(np is None, "numpy is not installed")
class ReaderTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.key = data.KEY_START + b", this is a made-up notice for a test"
        write_exe(self.folder, self.key)
        self.long = bytes(range(256)) * 80  # two blocks
        write_archive(self.folder, "chara_test", [(f"entry{i}", scramble(self.long[i:], self.key)) for i in range(7)])

    def test_finds_tables_and_unpacks_entries(self):
        game = data.Game(self.folder)
        self.assertEqual(len(game.resources), 1200)
        self.assertEqual(game.read(3), self.long[3:])
        self.assertEqual(game.size(3), len(self.long) - 3)
        costume, per_look = game.costumes(4)
        self.assertEqual((costume.index, costume.body), (0, 0))
        self.assertEqual(costume.hairs, [data.Hair(3, 5), data.Hair(0, 5)])
        self.assertEqual((per_look.index, per_look.body), (3, 0))
        self.assertEqual(per_look.hairs, [data.Hair(3, 5)])

    def test_rejects_damage(self):
        with self.assertRaisesRegex(ValueError, "game.exe"):
            data.Game(self.folder / "missing")
        lnk = self.folder / "chara_test.lnk"
        lnk.write_bytes(lnk.read_bytes()[:-40])
        with self.assertRaisesRegex(ValueError, "cut short"):
            data.Game(self.folder).read(0)
        with self.assertRaises((ValueError, zlib.error, struct.error)):
            data.unpack(scramble(self.long, self.key)[:200], np.frombuffer(self.key, np.uint8))


def block(tag, children, size, head=0, extra=0, sizes=None):
    """A chunk header with its tables right behind it, padded to `size`."""
    at = 0x30
    rows = struct.pack(f"<{len(children)}I", *children)
    more = struct.pack(f"<{len(sizes)}I", *sizes) if sizes else b""
    out = struct.pack("<8s9I", tag, 0, head, size, len(children), 0, 0, at, at + len(rows) if sizes else 0, extra)
    return (out.ljust(at, b"\0") + rows + more).ljust(size, b"\0")


@unittest.skipIf(np is None, "numpy is not installed")
class ColorSetTest(unittest.TestCase):
    def test_replaces_the_stand_ins(self):
        small, large = b"small texture 16", b"a large texture, kept in the other file"
        header = block(b"TTDH", [0x80, 0x90], 0x80) + struct.pack("<8I", 0, 0, 0, 0, 1, 0, 0, 0)
        tails = block(b"TTDL", [0x40], 0x80, sizes=[len(large)])
        table = block(b"TTDM", [0x80 + len(header) + len(tails)], 0x80, head=0x80, extra=0x80 + len(header),
                      sizes=[len(small)]) + header + tails + small
        counts, wanted = struct.pack("<4I", 2, 0, 4, 1), struct.pack("<4i", -1, 1, 0, 1)
        colors = block(b"texch", [0x80, 0x90, 0xA0], 0x80) + counts + wanted + table
        model = SimpleNamespace(textures=["one", "two", "three"])  # one fewer than the set counts
        data.replace_textures(model, colors, bytes(0x40) + large)
        self.assertEqual(model.textures[0], "one")
        self.assertEqual([source[at:at + size] for source, at, size in model.textures[1:]], [large, small])
        empty = SimpleNamespace(textures=["one"])
        data.replace_textures(empty, block(b"texch", [0x80, 0, 0], 0x80) + counts, b"")
        self.assertEqual(empty.textures, ["one"])


OFFSETS = {0: (0, .2, 0), 1: (0, .3, 0), 6: (.09, -.02, 0), 12: (-.09, -.02, 0), 7: (0, -.42, 0), 13: (0, -.42, 0),
           3: (0, -.4, 0), 9: (0, -.4, 0), 8: (.17, .2, 0), 14: (-.17, .2, 0), 4: (.27, 0, 0), 10: (-.27, 0, 0),
           5: (.24, 0, 0), 11: (-.24, 0, 0)}
COLORS, RECORD = 256, 304  # where a made-up model keeps its material
EYE = np.array((.03, .11, .08)) if np is not None else None


def body_model(parts=()):
    """A body in an A-pose whose chest pivots higher, and whose limbs are longer, than the host's."""
    at = {0: (0, .9, 0), 2: (0, 1.2, 0), 1: (0, 1.5, 0), 6: (.1, .87, 0), 12: (-.1, .87, 0), 7: (.12, .44, 0),
          13: (-.12, .44, 0), 3: (.14, .02, 0), 9: (-.14, .02, 0), 8: (.16, 1.38, 0), 14: (-.16, 1.38, 0),
          4: (.35, 1.2, 0), 10: (-.35, 1.2, 0), 5: (.52, 1.03, 0), 11: (-.52, 1.03, 0)}
    nodes = [f"MOT{b:02d}_x" for b in sorted(at)] + ["OPT_Face_l_eye", "OPT_acs_tail"]
    nodes[1] = "MOT01_Head"
    bind = np.tile(np.eye(4), (len(nodes), 1, 1))
    bind[:, 3, :3] = [at[b] for b in sorted(at)] + [(.03, 1.56, .06), (0, .8, -.1)]
    parent = [-1] * len(at) + [1, 0]
    material = SimpleNamespace(children=[COLORS])
    model = SimpleNamespace(name="body", nodes=nodes, parent=parent, bind=bind, parts=list(parts),
                            data=bytes(COLORS) + struct.pack("<12f", *[.5] * 12) + bytes(4 * 52),
                            chunks={"MtrCol": material}, texture=lambda number: dds(b"DXT1", bytes(8)))
    model.node = lambda name: nodes.index(name) if name in nodes else None
    return model


def dds(form, blocks):
    head = bytearray(128)
    struct.pack_into("<4s", head, 0, b"DDS ")
    struct.pack_into("<2I", head, 12, 4, 4)
    head[84:88] = form
    return bytes(head) + blocks


def part(name, position, weights, faces, **more):
    """`weights` is one {node: weight} per vertex."""
    width = max(map(len, weights))
    joint, weight = np.zeros((len(position), width), int), np.zeros((len(position), width))
    for i, row in enumerate(weights):
        joint[i, :len(row)], weight[i, :len(row)] = list(row), list(row.values())
    fields = dict(object=name, node=0, buffer=(name, 0), position=np.array(position, float),
                  normal=np.tile((0., 0, 1), (len(position), 1)), uv=np.zeros((len(position), 2)), weight=weight,
                  joint=joint, faces=np.array(faces), textures=[(0, 0, 0)], blend=False, words=(0, 0), record=RECORD)
    return SimpleNamespace(**{**fields, **more})


@unittest.skipIf(np is None, "numpy is not installed")
class ConverterTest(unittest.TestCase):
    def rig(self, model=None, **options):
        return costume_doa5.Rig(model or body_model(), None, {b: np.array(v, float) for b, v in OFFSETS.items()}, EYE,
                                **options)

    def test_slim_takes_girth_but_no_length(self):
        rig, slim, one = self.rig(), self.rig(slim=True), np.eye(15)
        for bone, along in ((8, .6), (4, .2), (6, .5)):
            end = rig.origin5[costume_doa5.LIMB_END[bone]]
            axis = rig.origin5[bone] + along * (end - rig.origin5[bone])
            points = axis + np.array([(0, 0, 0), (0, 0, .05)])
            was, now = (r.warp(points, np.tile(one[bone], (2, 1))) for r in (rig, slim))
            np.testing.assert_allclose(now[0], was[0], atol=1e-9)
            size = costume_doa5.SLIM_LIMBS[bone][0]
            np.testing.assert_allclose(now[1] - now[0], size * (was[1] - was[0]), atol=1e-9)
        ribs = np.array([(.1, 1.2, .1), (-.1, 1.2, .1)])
        was, now = (r.warp(ribs, np.tile(one[0], (2, 1))) for r in (rig, slim))
        self.assertTrue((np.abs(now[:, 0]) < np.abs(was[:, 0])).all())
        np.testing.assert_allclose(now[:, 1], was[:, 1], atol=1e-9)

    def test_rig_lands_joints_and_eyes_on_the_host(self):
        for slim in (False, True):
            with self.subTest(slim=slim):
                self.check_joints(self.rig(slim=slim))

    def check_joints(self, rig):
        one = np.eye(15)
        for bone, end in costume_doa5.LIMB_END.items():
            for moved in (bone, end):  # both bones carry the shared joint to the same place
                got = rig.warp(rig.origin5[end][None], one[moved:moved + 1])[0]
                np.testing.assert_allclose(got, rig.origin2[end], atol=1e-9)
        for shoulder in (8, 14, 6, 12):  # the torso meets the limbs there
            root = 0 if shoulder in (8, 14) else 2
            np.testing.assert_allclose(rig.warp(rig.origin5[shoulder][None], one[root:root + 1])[0],
                                       rig.origin2[shoulder], atol=1e-9)
        eye = rig.warp(rig.body.bind[-2][3, :3][None], one[1:2])[0]
        np.testing.assert_allclose(eye, rig.origin2[1] + EYE, atol=1e-9)

    def test_corners_between_objects_hang_on_one_bone(self):
        # A strip down the left leg: thigh, knee, shin. Corners 2 and 3 are the knee's own.
        ys = (.7, .7, .44, .44, .2, .2)
        position = [(.1 + .02 * (i % 2), y, 0) for i, y in enumerate(ys)]
        node = {b: i for i, b in enumerate(range(15))}
        weights = [{node[6]: 1.}] * 2 + [{node[6]: .5, node[7]: .5}] * 2 + [{node[7]: 1.}] * 2
        faces = [(0, 1, 2), (1, 2, 3), (2, 3, 4), (3, 4, 5), (0, 1, 0)]
        shin = part("shin", [(.1, .2, 0), (.12, .2, 0), (.1, .1, 0)], [{node[7]: 1.}] * 3, [(0, 1, 2)])
        body = body_model([part("leg", position, weights, faces[:4]), shin])
        model = costume_doa5.build_model("test", [body], self.rig(body))
        self.assertEqual(set(model.joint), {7})
        joint = model.mesh[model.joint[7]]
        by_height = dict(zip(model.surface.bind[model.source[model.joint[7]], 1].round(2), joint.weights[:, 0]))
        # The shin's corner is shared with a rigid object, so it follows the shin alone.
        self.assertEqual(by_height, {.7: 0., .44: .5, .2: 1.})
        self.assertEqual(sorted(model.high), list(range(15)))
        self.assertEqual(sorted(model.shadow), list(range(15)))

    def test_loose_trim_stiffens_only_when_the_joints_are_full(self):
        both = {0: .4, 2: .6}  # nodes: hips and chest
        strip = [(x, 1., 0) for x in (0, .2, .4)]
        petals = [(x + dx, 1.1, .1) for x in (0, .1) for dx in (0, .01, .02)]
        skin = part("skin", strip, [both] * 3, [(0, 1, 2)])
        trim = part("trim", petals, [both] * 3 + [{0: .1, 2: .9}] * 3, [(0, 1, 2), (3, 4, 5)])
        body = body_model([skin, trim])
        for limit, stiff in ((9, 0), (6, 1), (1, 2)):
            surface = costume_doa5.Surface([body], self.rig(body), lambda model: ())
            with mock.patch.object(costume_doa5, "JOINT_VERTICES", limit):
                self.assertEqual(costume_doa5.stiffen_trim(surface, surface.faces), stiff)
            solid = (surface.bones[:, 0] == 1).tolist()
            # The petal that bends least goes first; the skin always bends.
            self.assertEqual(solid, [False] * 3 + [stiff == 2] * 3 + [stiff >= 1] * 3)

    def test_cloth_and_eyes_leave_the_body(self):
        tail, eye = 16, 15
        cloth = part("skirt", [(0, .8, 0), (.1, .8, 0), (0, .7, 0)], [{0: 1.}, {0: 1.}, {tail: 1.}], [(0, 1, 2)])
        ball = part("eye", [(.03, 1.56, .06), (.04, 1.56, .06), (.03, 1.57, .06)], [{eye: 1.}] * 3, [(0, 1, 2)])
        body = body_model([cloth, ball])
        surface = costume_doa5.Surface([body], self.rig(body), lambda model: {tail})
        self.assertEqual(surface.loose.tolist(), [0, 0, 1, 0, 0, 0])
        model = costume_doa5.build_model("test", [body], self.rig(body), lambda model: {tail})
        np.testing.assert_allclose(model.vertices[model.high[17]][0, :3], (0, 0, 0), atol=1e-6)
        piece, = model.cloth
        self.assertEqual((piece.bone, piece.head, len(piece.position)), (2, False, 3))
        self.assertEqual(model.extra[1], [(2, piece.object)])
        self.assertEqual(model.extra[9], [(2, piece.object)])
        self.assertNotIn(piece.object, model.high.values())

    def test_skips_spares_but_keeps_strands(self):
        for name in ("*_sweat_chest", "WGT_zdmodel", "WGT_body_brk", "WGT_hair_a"):
            self.assertTrue(costume_doa5.skipped(name), name)
        for name in ("WGT_wet_strand", "WGT_nonebrk", "WGT_hair_b", "WGT_glasses"):
            self.assertFalse(costume_doa5.skipped(name), name)
        self.assertTrue(costume_doa5.skipped("WGT_glasses", True))

    def test_wet_cloth_is_solid_and_lace_is_not(self):
        def block(low, high, codes):
            return bytes([low, high]) + sum(c << 3 * i for i, c in enumerate(codes)).to_bytes(6, "little") + bytes(8)
        uv = [((x + .5) / 4, (y + .5) / 4) for y in range(4) for x in range(4)]
        for blocks, wet in ((block(100, 90, [0] * 16), True), (block(0, 255, [0] * 11 + [1] * 5), False)):
            model = body_model()
            model.texture = lambda number, blocks=blocks: dds(b"DXT5", blocks)
            words = [0] * 52
            words[costume_doa5.DEPTH_WRITE] = 1
            model.data = bytes(RECORD) + struct.pack("<52I", *words)
            cloth = part("cloth", [(0, 0, 0)] * 16, [{0: 1.}] * 16, [(i, i, i) for i in range(16)], uv=np.array(uv))
            self.assertEqual(costume_doa5.wet_cloth(model, cloth, 0), wet)

    def test_a_cut_out_texture_is_see_through(self):
        for limit in (0, 192):
            model = body_model([part("lace", [(0, 1., 0), (.1, 1., 0), (0, 1.1, 0)], [{0: 1.}] * 3, [(0, 1, 2)])])
            words = [0] * 52
            words[costume_doa5.ALPHA_CUT] = limit
            model.data = model.data[:RECORD] + struct.pack("<52I", *words)
            looks = costume_doa5.build_model("test", [model], self.rig(model)).surface.looks
            self.assertEqual([k.blend for k in looks], [limit != 0])

    def test_a_tint_changes_only_the_color(self):
        from PIL import Image

        def pixels(fmt, blocks):
            return np.asarray(Image.frombytes("RGBA", (4, 4), blocks, "bcn", (1 if fmt == 12 else 3,))).astype(int)

        light, dark, codes = 0x6B4D, 0x4208, 0b11100100_00011011_11100100_00011011
        for fmt, head in ((12, b""), (15, bytes(range(8)))):
            for ends in ((light, dark), (dark, light)):  # the second is DXT1's see-through kind
                old = head + struct.pack("<2HI", *ends, codes)
                for tint in ((1.5, 1.2, 0.8), (0.4, 2.0, 1.0)):
                    was, now = pixels(fmt, old), pixels(fmt, costume_doa5.tinted(fmt, old, tint))
                    np.testing.assert_array_equal(now[..., 3], was[..., 3])
                    np.testing.assert_allclose(now[..., :3], was[..., :3] * tint, atol=9)

    def test_each_block_can_have_its_own_tint(self):
        blocks = struct.pack("<2HI", 0x6B4D, 0x4208, 0x1BE4) * 2
        tint = np.array([[(1.5, 1.2, .8)], [(1., 1, 1)]])
        self.assertEqual(costume_doa5.tinted(12, blocks, tint),
                         costume_doa5.tinted(12, blocks[:8], tint[0, 0]) + costume_doa5.tinted(12, blocks[8:], tint[1, 0]))

    def test_specular_map_carries_the_material(self):
        def dxt1(red):  # one color, 4x4
            return dds(b"DXT1", struct.pack("<2HI", red << 11, 0, 0))
        colors = [0] * 8 + [.5, .5, .5, 32]
        out = costume_doa5.specular_map(dxt1(31), colors)
        self.assertEqual(out[84:88], b"DXT5")
        self.assertEqual(out[128:130], bytes([128, 128]))  # power 2^(1 + 8 * gloss) = 32
        self.assertEqual(struct.unpack_from("<H", out, 136)[0] >> 11, round(.5 * .3 * 31))
        self.assertIsNone(costume_doa5.specular_map(dxt1(0), colors))

    def test_maps_are_named_for_the_final_texture(self):
        triangle = part("skin", [(0, 1., 0), (.1, 1., 0), (0, 1.1, 0)], [{0: 1.}] * 3, [(0, 1, 2)],
                        textures=[(0, 0, 0), (1, 1, 1), (2, 2, 2)])
        body = body_model([triangle])
        images = {0: struct.pack("<2HI", 7, 0, 0), 1: struct.pack("<2HI", 9, 0, 0), 2: struct.pack("<2HI", 31 << 11, 0, 0)}
        body.texture = lambda number: dds(b"DXT1", images[number])
        model = costume_doa5.build_model("test", [body], self.rig(body))
        files = costume_doa5.material_files(model)
        key = costume_materials.texture_key(12, 4, 4, images[0])
        self.assertEqual(sorted(files), [costume_materials.file_name(12, 4, 4, key, k) for k in "ns"])
        self.assertEqual(files[costume_materials.file_name(12, 4, 4, key, "n")][128:], images[1])

    def test_a_second_color_layer_is_no_specular_map(self):
        def triangle(name, *textures):
            return part(name, [(0, 1., 0), (.1, 1., 0), (0, 1.1, 0)], [{0: 1.}] * 3, [(0, 1, 2)], textures=textures)
        body = body_model([triangle("skin", (0, 0, 0), (1, 0, 3)), triangle("dress", (0, 0, 1), (1, 2, 3)),
                           triangle("boot", (0, 0, 2), (1, 2, 4))])
        looks = costume_doa5.build_model("test", [body], self.rig(body)).surface.looks
        self.assertEqual([(k.specular, k.colors[8:11]) for k in looks],
                         [(None, (.5,) * 3), (None, (0,) * 3), (4, (.5,) * 3)])

    def test_hand_rest_shape_goes_into_the_model(self):
        node = {b: i for i, b in enumerate(range(15))}
        at = {0: (0, 1.2, 0), 1: (0, 1.6, 0), 5: (.55, 1, 0), 11: (-.55, 1, 0)}
        body = body_model([part(f"p{b}", [np.add(p, d) for d in ((0, 0, 0), (.01, 0, 0), (0, .01, 0))],
                                [{node[{0: 2}.get(b, b)]: 1.}] * 3, [(0, 1, 2)]) for b, p in at.items()])
        model = costume_doa5.build_model("test", [body], self.rig(body))
        skins = costume_doa5.pose_skins(model)
        self.assertEqual(set(skins), set(at))
        for skin in skins.values():  # its frame puts DOA5's vertices where the converter did
            np.testing.assert_allclose((skin.position @ skin.matrix[:3, :3] + skin.matrix[3, :3])[0], skin.local[0, :3],
                                       atol=.05)
            self.assertEqual(skin.faces.tolist(), [[0, 1, 2]])
            self.assertFalse(skin.fixed.any())
        rest = np.array([[[.1, .2, .3, 1, 0, 0]]])
        sets = [(skins[11].object, np.array([1]), rest), (skins[5].object | 0x80000000, np.array([2]), rest)]
        with mock.patch.object(costume_doa5, "morph_sets", return_value=sets):
            costume_doa5.add_poses(model, "kas", b"", b"")
        np.testing.assert_allclose(model.vertices[skins[11].object][1, :6], (.1, .2, .3, 1, 0, 0), atol=1e-6)
        np.testing.assert_allclose(model.vertices[skins[5].object][2, :6], (-.1, .2, .3, -1, 0, 0), atol=1e-6)

    def test_long_draws_are_split(self):
        body = body_model([part("skin", [(0, 1., 0), (.1, 1., 0), (0, 1.1, 0)], [{0: 1.}] * 3, [(0, 1, 2)] * 5)])
        with mock.patch.object(costume_doa5, "DRAW_TRIANGLES", 2):
            model = costume_doa5.build_model("test", [body], self.rig(body))
        self.assertEqual([len(m.indices) // 4 for m in model.mesh[model.high[2]].materials], [2, 2, 1])

    def test_forearms_turn_with_the_hand(self):
        # A strip down the right arm from above the elbow (0) past the wrist (1), and a loose band near the wrist.
        def on_arm(t, z):
            return -.35 - .17 * t, 1.2 - .17 * t, z
        along = np.linspace(-.3, 1.3, 13)
        upper, hand = np.clip((.2 - along) / .4, 0, 1), np.clip((along - .8) / .4, 0, 1)
        weights = [{14: u, 10: 1 - u - h, 11: h} for u, h in zip(upper, hand) for _ in range(2)]
        faces = [f for i in range(0, 24, 2) for f in ((i, i + 1, i + 2), (i + 1, i + 3, i + 2))]
        band = part("band", [on_arm(t, z) for t, z in ((.8, .1), (.9, .1), (.8, .11))], [{10: 1.}] * 3, [(0, 1, 2)])
        body = body_model([part("arm", [on_arm(t, z) for t in along for z in (0, .01)], weights, faces), band])
        model = costume_doa5.build_model("test", [body], self.rig(body))
        self.assertEqual(list(model.twist), [10])
        (bone, number), = model.extra[1]
        self.assertEqual((bone, len(model.source[number])), (129, 3))
        turn = dict(zip(model.source[model.twist[10]].tolist(), model.mesh[model.twist[10]].weights[:, 1]))
        self.assertTrue(all(turn[k] == 0 for k in turn.keys() & set(model.source[model.joint[10]].tolist())))
        self.assertTrue(all(turn[k] == 1 for k in turn.keys() & set(model.source[model.joint[11]].tolist())))
        self.assertTrue(any(0 < t < 1 for t in turn.values()))

    def test_a_missing_hand_and_a_heavy_chest_stay_still(self):
        body = body_model([part(f"p{b}", [(0, y, 0), (.01, y, 0), (0, y + .01, 0)], [{b: 1.}] * 3, [(0, 1, 2)])
                           for b, y in ((1, 1.6), (2, 1.2))])
        model = costume_doa5.build_model("test", [body], self.rig(body))
        skin = costume_doa5.pose_skins(model)[11]
        self.assertEqual((skin.object, len(skin.position)), (model.high[11], 0))
        still = np.zeros((3, 1, 3))
        chest = np.arange(3. * 5000 * 3).reshape(3, 5000, 3)
        sets = [(skin.object, np.array([0]), still)] * 4 + [(model.high[0], np.arange(5000), chest)]
        with mock.patch.object(costume_doa5, "morph_sets", return_value=sets):
            costume_doa5.add_poses(model, "kas", b"", b"")
        self.assertEqual(model.morphs[4][1].tolist(), [0])
        self.assertEqual(model.morphs[4][2].tolist(), [[[0, 1, 2]]] * 3)

    def test_parent_order_matches_offsets(self):
        self.assertEqual(set(OFFSETS), set(PARENT))


if __name__ == "__main__":
    unittest.main()
