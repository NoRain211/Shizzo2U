import math
import unittest

import doa4_flags as flags


class FlagTest(unittest.TestCase):
    def test_loop(self) -> None:
        rest = [(0.1 * x, -0.1 * y, 0.0) for y in range(4) for x in range(5)]
        poses = flags.loop(rest, 5, (0, 4), 0.0125, 1.0, 60)
        self.assertEqual(len(poses), 60)
        for pose in poses:
            self.assertEqual((pose[0], pose[4]), (rest[0], rest[4]))  # what holds it
            for i, length in ((5, 0.1), (16, 0.1)):  # and its threads hold, about
                self.assertLess(math.dist(pose[i], pose[i + 1]), 1.5 * length)
        steps = [max(math.dist(a, b) for a, b in zip(poses[i - 1], poses[i])) for i in range(60)]
        self.assertGreater(max(steps[1:]), 0.01)
        self.assertLess(steps[0], 1.5 * max(steps[1:]))  # no jump where it starts again

    def test_normals(self) -> None:
        flat = [(x, -y, 0.0) for y in range(3) for x in range(3)]
        self.assertEqual(set(flags.normals(flat, 3)), {(0.0, 0.0, 1.0)})


if __name__ == "__main__":
    unittest.main()
