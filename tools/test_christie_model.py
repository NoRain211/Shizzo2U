# SPDX-License-Identifier: GPL-3.0-or-later
import math
import struct
import unittest

if __package__:
    from . import christie_model as model
else:
    import christie_model as model


def channel(count, x, vertices):
    groups = struct.pack("<%dh" % (len(vertices) + 2), len(vertices), *vertices, 0)
    head = 12 + count * 4
    base = head + len(groups)
    offsets = [base + 6 * (i + 1) for i in range(count)]
    return (struct.pack("<3I", count, head, base) + struct.pack("<%dI" % count, *offsets)
            + groups + struct.pack("<3h", x, 0, 0)
            + b"".join(struct.pack("<3h", 0, i + 1, 0) for i in range(count)))


def lnk(hands):
    channels = {0: channel(1, 1, [0]), 2: channel(5, 2, [1]), 3: channel(2, 3, [2]), **hands}
    table = bytearray(struct.pack("<I9i", 9, *([-1] * 9)))
    for kind, data in channels.items():
        struct.pack_into("<I", table, 4 + kind * 4, len(table))
        table += data
    return b"LNK\0" + b"0100" + struct.pack("<4I", 1, 16, 32, 0) + bytes(8) + table


class HandTests(unittest.TestCase):
    def setUp(self):
        self.hands = {5: channel(10, 100, [1, 3]), 6: channel(10, -200, [2, 4]),
                      7: channel(10, 4, [0]), 8: channel(10, -4, [3])}
        self.tables = {0xfe: [0, 1, None, None, None, 2, None, None, None, None, None, 3]}
        self.vertices = [3, 2, 4, 5]

    def convert(self):
        return model.face(lnk(self.hands), self.tables, self.vertices)

    def test_positions_normals_and_mirrored_writer(self):
        apv, maps = self.convert()
        self.assertEqual(apv[:8], b"apv\0\x05\0\0\0")
        right, left, eyes, mouth, chest = struct.unpack_from("<5I", apv, 8)
        for rec, obj, x, pos, normal in ((right, 3, -200, (64, 128), 108),
                                        (left, 0x80000002, -100, (32, 96), 12)):
            n, target, nv, nn, table, vp, np = struct.unpack_from("<7I", apv, rec)
            self.assertEqual((n, target, nv, nn), (11, obj, 2, 1))
            self.assertEqual(struct.unpack_from("<2I", apv, vp), pos)
            self.assertEqual(model.u32(apv, np), normal)
            for i, y in enumerate((0, 3, 1, 2, 10, 9, 7, 8, 6, 4, 5)):
                p, q = struct.unpack_from("<2I", apv, table + 8 * i)
                self.assertEqual(apv[p:p + 24], struct.pack("<3f", x / 32767, y / 32767, 0) * 2)
                length = math.sqrt(16 + y * y)
                self.assertEqual(apv[q:q + 12], struct.pack("<3f", -4 / length, y / length, 0))
        for rec, n, obj in ((eyes, 3, 1), (mouth, 6, 1), (chest, 3, 0)):
            self.assertEqual(struct.unpack_from("<4I", apv, rec), (n, obj, 1, 0))
            self.assertEqual(model.u32(apv, rec + 24), 0)
        self.assertEqual(maps[1:], [model.EYE_CODES, model.MOUTH_CODES])

    def test_script_relative_codes_and_transition_lists(self):
        _, maps = self.convert()
        script = bytes(96) + model.apa_blob(96, maps)
        hand, eyes, mouth = struct.unpack_from("<3I", script, 104)
        count, codes, rows, table = struct.unpack_from("<4I", script, hand)
        self.assertEqual((count, rows), (5, 2))
        self.assertEqual(script[codes:codes + 10], bytes((0, 0, 1, 1, 10, 4, 6, 5, 3, 8)))
        for i, start in enumerate((0, 4)):
            source, ptr = struct.unpack_from("<2I", script, table + 8 * i)
            self.assertEqual(source, start)
            self.assertEqual(script[ptr:ptr + 13], bytes((1, 2, 2, 3, 5, 2, 6, 7, 8, 2, 9, 10, 255)))
        self.assertEqual((model.u32(script, eyes), model.u32(script, mouth)), (3, 8))

    def test_missing_hands_leave_face_intact(self):
        self.hands.clear()
        apv, maps = self.convert()
        self.assertEqual(apv[8:16], bytes(8))
        self.assertIsNone(maps[0])
        self.assertNotEqual(model.u32(apv, 16), 0)

    def test_reject_partial_or_mismatched_targets(self):
        del self.hands[8]
        with self.assertRaisesRegex(ValueError, "hand targets"):
            self.convert()
        self.hands[8] = channel(9, 1, [0])
        with self.assertRaisesRegex(ValueError, "hand targets"):
            self.convert()

    def test_validate_each_stream_against_its_object(self):
        for kind in self.hands:
            with self.subTest(kind=kind):
                original = self.hands[kind]
                self.hands[kind] = channel(10, 1, [4 if kind % 2 else 5])
                with self.assertRaisesRegex(ValueError, "vertex"):
                    self.convert()
                self.hands[kind] = original
        self.tables[0xfe][11] = None
        with self.assertRaisesRegex(ValueError, "object"):
            self.convert()


class CostumeTests(unittest.TestCase):
    def test_joint_list_flags_and_offsets_survive(self):
        for flag in (0x11, 0x21):
            joint = bytearray(224)
            struct.pack_into("<I", joint, 0, 8)
            struct.pack_into("<2I4B", joint, 8, 192, 32, 3, 0, 1, flag)
            struct.pack_into("<I", joint, 8 + (12 if flag == 0x11 else 16), 196)
            struct.pack_into("<5I", joint, 196, 2, 32, 64, 0xffffffff, 0xffffffff)
            self.assertEqual(model.convert_joints(joint), joint)

    def test_shin_ring_and_offsets_preserve_empty_nodes(self):
        for bone, sign in ((7, -1), (13, 1)):
            grid = bytearray(260)
            grid[:7] = bytes((0, 2, bone, 0, 1, 1, 2))
            struct.pack_into("<I", grid, 8, 0xc0)
            struct.pack_into("<2I", grid, 64, 96, 160)
            struct.pack_into("<I", grid, 76, 160)       # p4c: normal rebuild header
            struct.pack_into("<I", grid, 84, 212)       # p54: cloth_twist_limit
            struct.pack_into("<I", grid, 88, 112)       # p58: node offsets
            struct.pack_into("<16f", grid, 96, 1, 2, 3, 0, 999, 999, 999, 0, 4, 5, 6, 0, 999, 999, 999, 0)
            struct.pack_into("<I", grid, 168, 180)      # p4c->ptr2 seed list
            struct.pack_into("<2H4f", grid, 180, 3, 0, 1, 2, 3, 0)
            struct.pack_into("<H", grid, 200, 0xffff)
            struct.pack_into("<I2f", grid, 212, 2, 0.25, -0.5)
            model.turn_grid(grid, 0)
            self.assertEqual(grid[1], 1)
            self.assertEqual(struct.unpack_from("<16f", grid, 96),
                             (sign * 2, 3, sign, 0, 999, 999, 999, 0, sign * 5, 6, sign * 4, 0, 999, 999, 999, 0))
            self.assertEqual(struct.unpack_from("<I2f", grid, 212), (1, sign * -0.5, sign * 0.25))
            self.assertEqual(struct.unpack_from("<3f", grid, 184), (sign * 2, 3, sign))

    def test_unrecognized_rotated_grid_is_refused(self):
        grid = bytearray(96)
        grid[2] = 7
        with self.assertRaisesRegex(ValueError, "rotated cloth grid"):
            model.turn_grid(grid, 0)

    def test_shin_taper_becomes_y_capsule(self):
        for bone, sign in ((7, -1), (13, 1)):
            shape = struct.pack("<4B6f", bone, 7, 0, 0, 1, 2, 3, 5, -6, -1)
            self.assertEqual(model.convert_collision(shape),
                             struct.pack("<4B6f", bone, 2, 0, 0, 1, sign * 2, sign, 4, -6, -1))
