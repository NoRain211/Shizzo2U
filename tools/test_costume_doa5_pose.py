# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the DOA5 hand, face and chest shapes, on made-up data only."""
import unittest
from unittest import mock

try:
    import numpy as np
except ImportError:
    np = None

if np is not None:
    import costume_doa5_pose as pose

FINGERS = {"Thumb": (-0.02, -0.008, 0.035), "Index": (-0.07, 0.0, 0.02), "Middle": (-0.072, 0.0, 0.004),
           "Ring": (-0.07, 0.0, -0.012), "Pinky": (-0.066, 0.0, -0.027)}
LENGTHS = (0.03, 0.02, 0.018)


def tube(a, b, radius=0.006):
    """Points around the segment from a to b."""
    axis = (b - a) / np.linalg.norm(b - a)
    side = np.cross(axis, (0, 0, 1)) if abs(axis[2]) < 0.9 else np.cross(axis, (0, 1, 0))
    side /= np.linalg.norm(side)
    other = np.cross(axis, side)
    out = []
    for t in (0.2, 0.5, 0.8):
        for angle in np.linspace(0, 2 * np.pi, 6, endpoint=False):
            out.append(a + t * (b - a) + radius * (np.cos(angle) * side + np.sin(angle) * other))
    return np.array(out)


def hand(side="Right"):
    """A wrist at the origin, fingers along -x, palm down: (nodes, parent, joints, points, node of each point)."""
    nodes, parent, joints = [f"MOT{11 if side == 'Right' else 5:02d}_{side}Hand", f"OPT_Hand_{side}_Root"], [-1, 0], [
        np.zeros(3), np.zeros(3)]
    points, owner = [], []
    for finger, start in FINGERS.items():
        at = np.array(start)
        for k, length in enumerate(LENGTHS, 1):
            nodes.append(f"OPT_Hand_{side}_{finger}{k}")
            parent.append(1 if k == 1 else len(nodes) - 2)
            joints.append(at.copy())
            end = at + (-length, 0, 0)
            points.append(tube(at, end))
            owner += [len(nodes) - 1] * len(points[-1])
            at = end
    palm = np.array([(x, y, z) for x in np.linspace(-0.065, 0, 6) for y in (-0.008, 0.008)
                     for z in np.linspace(-0.03, 0.035, 5)])
    points.append(palm)
    owner += [0] * len(palm)
    return nodes, parent, np.array(joints), np.vstack(points), np.array(owner)


def skin(object_number, nodes, parent, joints, points, owner, fixed=None):
    bind = np.tile(np.eye(4), (len(nodes), 1, 1))
    bind[:, 3, :3] = joints
    normal = np.tile([0.0, 1.0, 0.0], (len(points), 1))
    return pose.Skin(object_number, nodes, parent, bind, points, normal, owner[:, None], np.ones((len(points), 1)),
                     np.eye(4), np.zeros(len(points), bool) if fixed is None else fixed, np.hstack([points, normal]))


def curl(nodes, parent, joints, points, owner, angles):
    """Points with each named finger bent by its (knuckle, middle, tip) angles toward the palm."""
    names = [n for n in nodes if n.startswith("OPT_Hand_") and n[-1].isdigit()]
    found = [nodes.index(n) for n in names]
    weight = (owner[:, None] == np.array(found)[None]).astype(float)
    rig_parent = [found.index(parent[i]) if parent[i] in found else -1 for i in found]
    rig = pose.Rig(names, rig_parent, joints[found], weight, np.zeros(len(names), bool))
    turn = np.zeros((len(names), 3))
    for b, name in enumerate(names):
        finger, k = name.split("_")[-1][:-1], int(name[-1])
        turn[b, 2] = np.radians(angles.get(finger, (0, 0, 0))[k - 1])
    rotation, joint = rig.frames(turn)
    return rig.skin(points, weight, rotation, joint)


def stock_hand():
    nodes, parent, joints, points, owner = hand()
    fist = curl(nodes, parent, joints, points, owner, {f: (60, 70, 50) for f in FINGERS if f != "Thumb"}
                | {"Thumb": (20, 30, 20)})
    point = curl(nodes, parent, joints, points, owner, {f: (60, 70, 50) for f in ("Middle", "Ring", "Pinky")})
    return np.stack([points, fist, point])


def head():
    """Head bone at the origin: a chin under a jaw joint, a brow, and still skin between."""
    nodes = ["MOT01_Head", "OPT_Face_Root", "OPT_Face_jaw", "OPT_Face_l_eyebrow_b"]
    parent = [-1, 0, 1, 1]
    joints = np.array([[0, 0, 0], [0, 0.05, 0], [0, 0.07, 0.03], [0.03, 0.13, 0.09]])
    chin = np.array([(x, y, z) for x in np.linspace(-0.03, 0.03, 7) for y in (0.02, 0.03, 0.04)
                     for z in (0.07, 0.08)])
    brow = np.array([(x, y, 0.095) for x in np.linspace(0.015, 0.045, 7) for y in (0.125, 0.135)])
    still = np.array([(x, y, 0.06) for x in np.linspace(-0.05, 0.05, 5) for y in np.linspace(0.06, 0.11, 4)])
    points = np.vstack([chin, brow, still])
    owner = np.array([2] * len(chin) + [3] * len(brow) + [0] * len(still))
    return nodes, parent, joints, points, owner, len(chin), len(brow)


def turned(points, joint, degrees):
    """Points turned about the x axis through joint (positive turns the front down)."""
    a = np.radians(degrees)
    m = np.array([[1, 0, 0], [0, np.cos(a), np.sin(a)], [0, -np.sin(a), np.cos(a)]]).T
    return (points - joint) @ m.T + joint


@unittest.skipIf(np is None, "numpy is required")
class RigTest(unittest.TestCase):
    def test_fit_finds_a_known_turn(self):
        nodes, parent, joints, points, owner = hand()
        target = curl(nodes, parent, joints, points, owner, {"Index": (30, 40, 20)})
        names = [n for n in nodes if n.startswith("OPT_Hand_Right_Index")]
        found = [nodes.index(n) for n in names]
        weight = (owner[:, None] == np.array(found)[None]).astype(float)
        rig = pose.Rig(names, [-1, 0, 1], joints[found], weight, np.zeros(3, bool))
        every = np.flatnonzero(weight.sum(1) > 0)
        turn, move, _ = pose._fit(rig, points, weight, [(every, target[every], 1.0)],
                                  lambda t, m: np.zeros((1, 3)), np.zeros((3, 3)), np.zeros((3, 3)), steps=20)
        self.assertTrue(np.allclose(np.degrees(turn[:, 2]), (30, 40, 20), atol=0.1))
        rotation, joint = rig.frames(turn, move)
        self.assertLess(np.abs(rig.skin(points, weight, rotation, joint) - target).max(), 1e-5)

    def test_rotation_vectors_round_trip(self):
        r = np.array([[0.3, -0.2, 0.5], [0.0, 0.0, 1e-13], [2.0, 1.0, -0.5]])
        back = np.array([pose._vector(m) for m in pose._rotations(r)])
        self.assertTrue(np.allclose(back[[0, 2]], r[[0, 2]], atol=1e-9))
        self.assertLess(np.abs(back[1]).max(), 1e-9)


@unittest.skipIf(np is None, "numpy is required")
class MorphSetsTest(unittest.TestCase):
    def setUp(self):
        pose._SOLVED.clear()
        nodes, parent, joints, points, owner = hand()
        stock = stock_hand()
        # A wrist corner shared with the forearm, and a fingertip corner split by a seam.
        fixed = np.zeros(len(points) + 1, bool)
        fixed[np.flatnonzero(np.abs(points[:, 0]) < 1e-9)] = True
        tip = int(np.argmin(points[:, 0]))
        self.tip = (tip, len(points))
        points = np.vstack([points, points[tip]])
        owner = np.append(owner, nodes.index("OPT_Hand_Right_Index2"))  # its weights differ; it must follow anyway
        self.right = skin(11, nodes, parent, joints, points, owner, fixed)
        left = hand("Left")
        mirror = np.array([-1.0, 1.0, 1.0])
        self.left = skin(5, left[0], left[1], left[2] * mirror, left[3] * mirror, left[4])
        hnodes, hparent, hjoints, hpoints, howner, chin, brow = head()
        self.head = skin(1, hnodes, hparent, hjoints, hpoints, howner)
        self.chin, self.brow = np.arange(chin), np.arange(chin, chin + brow)
        cnodes = ["MOT00_Hips", "MOT02_Chest"]
        cpoints = np.array([(x, 0.3, 0.1) for x in np.linspace(-0.1, 0.1, 5)])
        self.chest = skin(0, cnodes, [-1, 0], np.zeros((2, 3)), cpoints, np.ones(len(cpoints), int))
        mouth = np.stack([hpoints, hpoints.copy()])
        mouth[1, self.chin] = turned(hpoints[self.chin], hjoints[2], 10)
        eyes = np.stack([hpoints, hpoints.copy()])
        eyes[1, self.brow, 1] += 0.003
        chest = np.stack([cpoints, cpoints + (0, 0.01, 0), cpoints - (0, 0.01, 0)])
        # Set 1 is stored mirrored, so the made-up left hand's stock is the right one's.
        self.stock = {0: (stock[0], stock), 1: (stock[0], stock), 2: (hpoints, eyes), 3: (hpoints, mouth),
                      4: (cpoints, chest)}

    def fake_stock(self, template, xpr, k):
        rest, shapes = self.stock[k]
        moving = np.abs(shapes - rest).max(axis=(0, 2)) > 0
        return rest, shapes, moving

    def run_sets(self, count, skins=None):
        sets = [None] * count
        with mock.patch.object(pose, "apv_sets", return_value=sets), \
                mock.patch.object(pose, "_stock", side_effect=self.fake_stock):
            return pose.morph_sets(skins or {11: self.right, 5: self.left, 1: self.head, 0: self.chest},
                                   "made-up", b"", b"")

    def test_hands_reach_the_stock_shapes(self):
        out = self.run_sets(4)
        self.assertEqual(len(out), 4)
        stock = stock_hand()
        number, listed, poses = out[0]
        self.assertEqual(number, 11)
        self.assertEqual(poses.shape[0], 3)
        self.assertEqual(poses.shape[2], 6)
        # The seam corner averages two bones, so it is left out here.
        real = np.isin(listed, np.setdiff1d(np.arange(len(stock[0])), self.tip))
        for s in range(3):
            miss = np.linalg.norm(poses[s, real, :3] - stock[s, listed[real]], axis=1)
            self.assertLess(miss.max(), 0.004, f"shape {s}")

    def test_left_hand_is_stored_mirrored(self):
        out = self.run_sets(4)
        number, listed, poses = out[1]
        self.assertEqual(number, 5 | 0x80000000)
        right = out[0]
        stock = stock_hand()
        self.assertLess(np.linalg.norm(poses[1, :, :3] - stock[1, listed], axis=1).max(), 0.004)
        self.assertEqual(right[2].shape[0], poses.shape[0])

    def test_fixed_corners_stay_and_split_corners_move_together(self):
        number, listed, poses = self.run_sets(4)[0]
        fixed = np.flatnonzero(self.right.fixed)
        listed_fixed = np.isin(listed, fixed)
        if listed_fixed.any():
            self.assertTrue(np.allclose(poses[:, listed_fixed, :3], self.right.local[listed[listed_fixed], :3]))
        a, b = (int(np.flatnonzero(listed == i)[0]) for i in self.tip)
        self.assertTrue(np.array_equal(poses[:, a], poses[:, b]))

    def test_face_sets_split_the_head(self):
        out = self.run_sets(4)
        eyes, mouth = out[2], out[3]
        self.assertEqual(eyes[0], 1)
        self.assertEqual(mouth[0], 1)
        self.assertFalse(set(eyes[1].tolist()) & set(mouth[1].tolist()))
        self.assertTrue(set(self.chin.tolist()) <= set(mouth[1].tolist()))
        self.assertTrue(set(self.brow.tolist()) <= set(eyes[1].tolist()))
        hjoints = head()[2]
        want = turned(self.head.position[self.chin], hjoints[2], 10)
        got = mouth[2][1, np.isin(mouth[1], self.chin)]
        self.assertLess(np.linalg.norm(got - want, axis=1).max(), 0.001)
        lift = eyes[2][1, np.isin(eyes[1], self.brow), 1] - self.head.position[self.brow, 1]
        self.assertTrue(np.allclose(lift, 0.003, atol=0.0005))
        self.assertEqual(eyes[2].shape[2], 3)

    def test_chest_without_breast_bones_is_static(self):
        number, listed, poses = self.run_sets(5)[4]
        self.assertEqual(number, 0)
        self.assertEqual(listed.tolist(), [0])
        self.assertEqual(poses.shape, (3, 1, 3))
        self.assertTrue(np.allclose(poses, self.chest.local[0, :3]))

    def test_second_costume_reuses_the_solution(self):
        first = self.run_sets(4)
        with mock.patch.object(pose, "_solve_hand", side_effect=AssertionError("solved again")), \
                mock.patch.object(pose, "_solve_still", side_effect=AssertionError("solved again")):
            again = self.run_sets(4)
        for a, b in zip(first, again):
            self.assertTrue(np.array_equal(a[2], b[2]))

    def test_missing_object_is_an_error(self):
        with self.assertRaises(ValueError):
            self.run_sets(4, {11: self.right, 5: self.left, 0: self.chest})


if __name__ == "__main__":
    unittest.main()
