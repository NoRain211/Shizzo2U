# SPDX-License-Identifier: GPL-3.0-or-later
import struct
import unittest

import costume_materials as cm


class TextureKeyTest(unittest.TestCase):
    # recomp-runtime/texture_pack_test.cpp asserts the same keys of the C++.
    def test_keys_match_the_runtime(self):
        self.assertEqual(cm.texture_key(0x06, 4, 4, bytes(i & 255 for i in range(64))), 0x90B9F6D015002A1C)
        self.assertEqual(cm.texture_key(0x0C, 8, 8, bytes(i * 7 & 255 for i in range(32))), 0xCBAB05443ECB6F41)
        self.assertEqual(cm.texture_key(0x0F, 4, 4, bytes(255 - i for i in range(16))), 0x7197E3DE589EAC74)
        self.assertEqual(cm.texture_key(0x0B, 4, 2, bytes(range(8)), bytes(i * 3 & 255 for i in range(1024))),
                         0x643B87B7D9D7592E)

    def test_key_reads_level_zero_only(self):
        level0 = bytes(i * 7 & 255 for i in range(32))
        self.assertEqual(cm.texture_key(0x0C, 8, 8, level0 + b"mips"), cm.texture_key(0x0C, 8, 8, level0))
        with self.assertRaises(ValueError):
            cm.texture_key(0x0C, 8, 8, level0[:-1])
        with self.assertRaises(ValueError):
            cm.texture_key(0x19, 4, 4, bytes(16))

    def test_file_name(self):
        self.assertEqual(cm.file_name(0x0C, 256, 128, 0x90B9F6D015002A1C, "n"),
                         "256x128_90b9f6d015002a1c_DXT1_n.dds")
        self.assertEqual(cm.file_name(0x0F, 64, 64, 1, "s"), "64x64_0000000000000001_DXT5_s.dds")
        with self.assertRaises(ValueError):
            cm.file_name(0x0C, 4, 4, 1, "x")


class MakeDdsTest(unittest.TestCase):
    def test_dxt_levels(self):
        data = cm.make_dds("DXT5", 8, 4, [bytes(32), bytes(16), bytes(16), bytes(16)])
        self.assertEqual(data[:4], b"DDS ")
        height, width, pitch, _, mips = struct.unpack_from("<5I", data, 12)
        self.assertEqual((width, height, pitch, mips), (8, 4, 32, 4))
        self.assertEqual(data[84:88], b"DXT5")
        self.assertEqual(len(data), 128 + 80)

    def test_bgra_and_bad_levels(self):
        data = cm.make_dds("BGRA8", 2, 2, [bytes(16), bytes(4)])
        self.assertEqual(struct.unpack_from("<6I", data, 76), (32, 0x41, 0, 32, 0x00FF0000, 0x0000FF00))
        with self.assertRaises(ValueError):
            cm.make_dds("DXT1", 8, 8, [bytes(31)])
        with self.assertRaises(ValueError):
            cm.make_dds("BC7", 4, 4, [bytes(16)])


if __name__ == "__main__":
    unittest.main()
