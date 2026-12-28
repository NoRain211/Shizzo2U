# SPDX-License-Identifier: GPL-3.0-or-later
import struct
from types import SimpleNamespace
import unittest

import numpy as np

import costume_doa5_cloth as cloth


def chunk(tag, children, head=0x30, header=b""):
    """A TMC chunk: 0x30-byte header (plus `header` up to `head`), child offset table, children."""
    table = head
    body = bytearray()
    offsets = []
    at = table + 4 * len(children)
    at += -at % 16
    for child in children:
        if child is None:
            offsets.append(0)
            continue
        offsets.append(at + len(body))
        body += child + bytes(-len(child) % 16)
    out = bytearray(head)
    out[:8] = tag.ljust(8, b"\0")
    out[0x30:0x30 + len(header)] = header
    out += struct.pack(f"<{len(children)}I", *offsets)
    out += bytes(at - len(out)) + body
    struct.pack_into("<9I", out, 8, 0x01010000, head, len(out), len(children), len(children), 0, table, 0, 0)
    return bytes(out)


def leaf(rows, stride):
    out = bytearray(0x30) + b"".join(rows)
    struct.pack_into("<9I", out, 8, 0x01010000, 0x30, len(out), len(rows), len(rows), 0, 0x30, 0, 0)
    return bytes(out)


def acs_model(root, rows, links):
    """A TMC holding one ACSCLS group. rows: (node, parent row), links: (a, b, wa, wb, stiffness)."""
    packed_rows = []
    for node, prow in rows:
        words = [0] * 40
        words[:16] = struct.unpack("<16I", struct.pack("<16f", *np.eye(4).ravel()))
        words[34], words[35] = node, prow << 16
        packed_rows.append(struct.pack("<40I", *words))
    packed_links = []
    for a, b, wa, wb, stiff in links:
        words = bytearray(96)
        struct.pack_into("<f", words, 0, 0.05)
        struct.pack_into("<f", words, 16, wa)
        struct.pack_into("<f", words, 32, wb)
        struct.pack_into("<f", words, 48, stiff)
        struct.pack_into("<I", words, 80, a | b << 16)
        packed_links.append(bytes(words))
    group = chunk(b"", [leaf(packed_rows, 160), leaf(packed_links, 96)], head=0xA0,
                  header=bytes(0x60) + struct.pack("<I", root))
    acs = chunk(b"ACSCLS", [chunk(b"", [group])])
    return chunk(b"TMC", [None] * 16 + [acs])


class FakeRig:
    def __init__(self):
        self.origin2 = {b: np.zeros(3) for b in range(15)}
        self.origin2[0] = np.array([0, 0.3, 0])
        self.origin2[1] = np.array([0, 0.6, 0])
        self.body = SimpleNamespace(nodes=["MOT00_Hips"], parts=[], parent=[-1], data=chunk(b"TMC", [None] * 11),
                                head=False)

    def fold(self, tmc):
        out = np.zeros((len(tmc.nodes), 15))
        out[:, 1 if tmc.head else 2] = 1
        return out

    def place_nodes(self, tmc):
        out = np.tile(np.eye(4), (len(tmc.nodes), 1, 1))
        out[:, 3, :3] = tmc.at
        return out

    def warp(self, points, weights):
        return points


def skirt():
    nodes = ["MOT00_Hips", "WGT_acs_skirt", "OPT_acs_skirt0", "OPT_acs_skirt1", "OPT_acs_skirt2", "OPT_acs_skirt3"]
    at = np.array([[0, 0, 0], [0, 0, 0], [0.1, -0.05, 0], [0.1, -0.15, 0], [0.1, -0.25, 0], [0.1, -0.35, 0]])
    # Flat siblings: ACSCLS row parents chain them; row 0 has weight zero in every constraint (pinned).
    # Row 3 starts a second chain on the group root; rows 2 and 3 share a cross link, rows 0 and 2 a bend.
    data = acs_model(1, [(2, 0), (3, 0), (4, 1), (5, 3)],
                     [(0, 1, 0.0, 1.0, 10.0), (1, 2, 0.5, 0.5, 10.0), (0, 2, 0.0, 1.0, 1.0), (2, 3, 0.5, 0.5, 5.0)])
    return SimpleNamespace(nodes=nodes, parent=[-1, 0, 1, 1, 1, 1], data=data, at=at, head=False)


def hair():
    nodes = ["MOT01_Head", "OPT_acs_tail_root", "OPT_acs_tail1", "OPT_acs_tail2"]
    at = np.array([[0, 0.6, 0], [0, 0.65, -0.1], [0, 0.55, -0.12], [0, 0.45, -0.13]])
    return SimpleNamespace(nodes=nodes, parent=[-1, 0, 1, 2], data=chunk(b"TMC", [None] * 11),
                           at=at, head=True)


def read_layers(data):
    magic, version, count, _ = struct.unpack_from("<4s3I", data)
    pos, layers = 16, []
    for _ in range(count):
        nodes, links, colliders, objects, *_ = struct.unpack_from("<4I3fI", data, pos)
        pos += 32
        rows = [struct.unpack_from("<HBB3f3f3fI", data, pos + 44 * i) for i in range(nodes)]
        pos += 44 * nodes
        pairs = [struct.unpack_from("<2H2f", data, pos + 12 * i) for i in range(links)]
        pos += 12 * links + 48 * colliders
        objs = []
        for _ in range(objects):
            obj, bone, _, count_v = struct.unpack_from("<HBBI", data, pos)
            verts = [struct.unpack_from("<3f3f4H4B", data, pos + 8 + 36 * i) for i in range(count_v)]
            objs.append((obj, bone, verts))
            pos += 8 + 36 * count_v
        layers.append((rows, pairs, colliders, objs))
    return magic, version, layers, pos


class Doa5ClothTests(unittest.TestCase):
    def test_acscls_rows_give_flat_chains_their_parents(self):
        (root, node, prow, pinned, links), = cloth.acs_groups(skirt())
        self.assertEqual(root, 1)
        self.assertEqual(node.tolist(), [2, 3, 4, 5])
        self.assertEqual(prow.tolist(), [0, 0, 1, 3])
        self.assertEqual(pinned.tolist(), [True, False, False, False])
        parent, cross = cloth.chains(skirt())
        self.assertEqual(parent, {3: 2, 4: 3, 5: 1})
        self.assertEqual(cross, [(4, 5, 5.0)])

    def test_node_chains_without_acscls_follow_the_hierarchy(self):
        self.assertEqual(cloth.dynamic_nodes(hair()), {2, 3})
        self.assertEqual(cloth.kind_of("OPT_acs_fronthair_left2", True), "bangs")
        self.assertEqual(cloth.kind_of("OPT_acs_himolong3", False), "ribbon")
        self.assertEqual(cloth.kind_of("OPT_acs_gown3", False), "skirt")

    def test_make_layers_packs_parent_first_nodes_and_skin_weights(self):
        rig, body, head = FakeRig(), skirt(), hair()
        pieces = [
            SimpleNamespace(object=20, bone=2, tmc=body, head=False,
                            position=np.array([[0.1, -0.1, 0], [0.1, -0.3, 0], [0.1, 0, 0]]),
                            normal=np.array([[0, 0, 1.0]] * 3),
                            weight=np.array([[0.6, 0.4], [1.0, 0], [1.0, 0]]),
                            joint=np.array([[3, 4], [5, 0], [0, 0]]), held=np.array([-1, -1, 2])),
            SimpleNamespace(object=21, bone=1, tmc=head, head=True,
                            position=np.array([[0, 0.5, -0.12]]), normal=np.array([[0, 0, -1.0]]),
                            weight=np.array([[0.5, 0.5]]), joint=np.array([[2, 3]])),
        ]
        notes = []
        magic, version, layers, end = read_layers(cloth.make_layers(pieces, rig, notes))
        self.assertEqual((magic, version, len(layers), notes), (b"MCL0", 2, 2, []))
        hair_layer, body_layer = layers  # hair first
        for rows, pairs, colliders, objs in layers:
            for i, row in enumerate(rows):
                parent, moving = row[0], row[2]
                self.assertEqual(moving == 1, parent != 0xFFFF)
                self.assertTrue(parent == 0xFFFF or parent < i)
            for _obj, _bone, verts in objs:
                for v in verts:
                    self.assertEqual(sum(v[10:14]), 255)
                    self.assertTrue(all(n < len(rows) for n in v[6:10]))
            self.assertEqual(colliders, len(cloth.CAPSULES))
        rows, pairs, _, ((obj, bone, verts),) = body_layer
        self.assertEqual((obj, bone, len(verts)), (20, 2, 3))
        self.assertEqual(sum(r[2] for r in rows), 3)  # skirt1..3 move; skirt0 and the root anchor them
        self.assertEqual(len(pairs), 1)  # the ACSCLS cross link
        first = verts[0]
        self.assertEqual(first[10:12], (153, 102))
        self.assertTrue(rows[first[6]][2] and rows[first[7]][2])
        held = verts[2]
        self.assertEqual(held[10], 255)
        self.assertEqual((rows[held[6]][1], rows[held[6]][2]), (2, 0))  # pinned to bone 2, static
        _, _, _, ((obj, bone, verts),) = hair_layer
        self.assertEqual((obj, bone), (21, 1))
        self.assertEqual(verts[0][10:12], (128, 127))

    def test_cloth_meets_only_the_limbs_near_it(self):
        piece = SimpleNamespace(object=20, bone=2, tmc=skirt(), head=False, position=np.zeros((1, 3)),
                                normal=np.zeros((1, 3)), weight=np.ones((1, 1)), joint=np.full((1, 1), 3))
        strand = SimpleNamespace(**{**vars(piece), "object": 21, "bone": 1, "tmc": hair(), "head": True})
        hair_layer, body_layer = read_layers(cloth.make_layers([piece, strand], FakeRig()))[2]
        for (rows, *_), near, far in ((body_layer, (6, 13, 2), (4, 11, 1)), (hair_layer, (1, 0, 8), (6, 13, 4))):
            met = {capsule[0] for k, capsule in enumerate(cloth.CAPSULES) if rows[-1][12] >> k & 1}
            self.assertTrue(rows[-1][2])
            self.assertEqual((met >= set(near), met & set(far)), (True, set()))

    def test_make_layers_leaves_objects_past_the_budget_rigid(self):
        rig, body = FakeRig(), skirt()
        big = cloth.MAX_SLOT_VERTICES + 1
        piece = SimpleNamespace(object=20, bone=2, tmc=body, head=False, position=np.zeros((big, 3)),
                                normal=np.zeros((big, 3)), weight=np.ones((big, 1)), joint=np.full((big, 1), 3))
        notes = []
        self.assertEqual(cloth.make_layers([piece], rig, notes), b"")
        self.assertEqual(len(notes), 1)


if __name__ == "__main__":
    unittest.main()
