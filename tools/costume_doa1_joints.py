# SPDX-License-Identifier: GPL-3.0-or-later
"""Bend Dead or Alive 1 limbs smoothly by turning their ends into DOA2U joint meshes.

DOA1 draws every limb as one rigid object, so a bent knee or elbow shows a hard edge. DOA2U
draws joint meshes whose vertices follow the bone and its parent by a weight of 0 to 16.
"""
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa4_rig import PARENT, WRIST

ON_PARENT = 16  # the weight of a vertex that moves with the parent alone
REACH = 0.15    # how far a bend reaches along a limb, as a share of the limb's length
KNEES = {6: 7, 12: 13}  # hip -> knee, the other end of the limb that bends there
ARMS = {4: 1, 10: -1}   # elbow -> the side its arm points to; legs point down
# Joint -> where its bend starts and ends, in reaches. The waist stays rigid, so a bend at the hip
# lies entirely on the thigh. Shoulders are left out: DOA1 models arms stretched sideways, and a
# bend would keep the top of a lowered arm up like a shoulder pad. So are wrists: DOA2U twists
# their parent frame apart from the forearm, which would tear the sleeve.
BENDS = {
    **dict.fromkeys((3, 4, 7, 9, 10, 13), (-1, 1)),
    **dict.fromkeys((6, 12), (0, 1)),
}
CUTS = 4         # steps of a bend
LONG_HEM = 0.1   # a waist that reaches this far below the hips is a shirt over the thighs: Gen Fu's


def triangles(strip):
    """(n, 3) corners of a strip's triangles, all wound the same way."""
    strip = np.asarray(strip)
    out = np.stack([strip[:-2], strip[1:-1], strip[2:]], 1)
    out[1::2] = out[1::2, ::-1]
    return out[(out[:, 0] != out[:, 1]) & (out[:, 1] != out[:, 2]) & (out[:, 0] != out[:, 2])]


def strip_of(corners):
    """One strip of separate triangles; the repeated corners keep them apart and wound alike."""
    a, b, c = np.asarray(corners, int).reshape(-1, 3).T
    return np.stack([a, a, c, b, b, b], 1).reshape(-1)


def between(verts, i, j, share):
    """The vertex `share` of the way along an edge; the same for both directions of the edge."""
    if tuple(verts[j]) < tuple(verts[i]):
        i, j, share = j, i, 1 - share
    out = verts[i] + share * (verts[j] - verts[i])
    out[3:6] /= np.sqrt((out[3:6] ** 2).sum()) or 1
    return out


def _cut(verts, corners, heights, level):
    """Split the triangles that cross `level`. Appends to the lists `verts` and `heights`."""
    out, made = [], {}
    side = [0 if abs(h - level) < 1e-6 else 1 if h > level else -1 for h in heights]
    for corner in corners:
        sides = [side[v] for v in corner]
        if min(sides) >= 0 or max(sides) <= 0:
            out.append(tuple(corner))
            continue
        halves = {1: [], -1: []}
        for i, j in zip(corner, (*corner[1:], corner[0])):
            for sign, half in halves.items():
                if side[i] in (0, sign):
                    half.append(i)
            if side[i] * side[j] < 0:
                key = min(i, j), max(i, j)
                if key not in made:
                    made[key] = len(verts)
                    verts.append(between(verts, i, j, (level - heights[i]) / (heights[j] - heights[i])))
                    heights.append(level)
                for half in halves.values():
                    half.append(made[key])
        for half in halves.values():
            out += [(half[0], *half[k:k + 2]) for k in range(1, len(half) - 1)]
    return out


class _Bend:
    """How far a point next to a joint follows the parent, by its height: the distance past the joint."""

    def __init__(self, bone, offsets):
        self.axis, self.sign = (0, ARMS[bone]) if bone in ARMS else (1, -1)
        reach = REACH * abs(float(offsets[KNEES.get(bone, bone)][self.axis]))
        self.start, self.end = (reach * at for at in BENDS.get(bone, (0, 1)))
        self.levels = [self.start + (self.end - self.start) * k / CUTS for k in range(CUTS + 1)]
        # A limb that stays rigid is all parent or all child.
        self.child_bends = bone in BENDS and self.end > 0
        self.parent_bends = bone in BENDS and self.start < 0

    def heights(self, points, from_parent):
        out = self.sign * points[:, self.axis].astype(float)
        if from_parent:
            return out if self.parent_bends else np.full(len(out), self.start)
        return out if self.child_bends else np.full(len(out), self.end)

    def weights(self, heights):
        share = (self.end - np.asarray(heights)) / (self.end - self.start)
        return np.floor(ON_PARENT * np.clip(share, 0, 1) + 0.5).astype(int)

    def cut(self, verts, corners, heights):
        for level in self.levels:
            corners = _cut(verts, corners, heights, level)
        return corners


def _take(mesh, shift, cuts, wanted, weigh):
    """Cut triangles off a limb mesh. Returns [(material, corner vertices, weights)] in the joint's space.

    `cuts` lists (heights of points, level); `wanted` and `weigh` take points in the joint's space.
    """
    verts = mesh.verts.astype(float)
    verts[:, :3] += shift
    verts, strips, taken = list(verts), [], []
    for record, strip in mesh.strips:
        corners = triangles(strip).tolist()
        for heights, level in cuts:
            corners = _cut(verts, corners, list(heights(np.array(verts))), level)
        kept, ends = [], []
        for corner in corners:
            (ends if wanted(np.array([verts[v] for v in corner])) else kept).append(corner)
        if kept:
            strips.append((record, strip_of(kept)))
        if ends:
            points = np.array([verts[v] for corner in ends for v in corner])
            taken.append((record, points, weigh(points)))
    if not strips or not taken:
        return []  # nothing next to the joint, or nothing else
    added = np.array(verts[len(mesh.verts):], float).reshape(-1, 8)
    added[:, :3] -= shift
    mesh.verts = np.concatenate([mesh.verts, added.astype("<f4")])
    mesh.strips = strips
    return taken


def _take_end(mesh, shift, bend, from_parent):
    """The bending end of a limb."""
    def heights(points):
        return bend.heights(points, from_parent)

    def wanted(points):
        at = heights(points)
        return at.min() >= bend.start - 1e-6 if from_parent else at.max() <= bend.end + 1e-6

    return _take(mesh, shift, [(heights, level) for level in bend.levels], wanted,
                 lambda points: bend.weights(heights(points)))


def _take_hem(waist, hip, bend):
    """One side of a long shirt's hem. It bends like the thigh below it; its middle stays with the waist."""
    if hip[1] - float(waist.verts[:, 1].min()) < LONG_HEM:
        return []

    def outward(points):
        return 2 * (points[:, 0] / hip[0] + 1)  # 0 in the middle of the body, 1 halfway to the joint

    def depth(points):
        return bend.heights(points, False)

    def weigh(points):
        share = np.clip(depth(points) / bend.end, 0, 1) * np.clip(outward(points), 0, 1)
        return np.floor(ON_PARENT * (1 - share) + 0.5).astype(int)

    return _take(waist, -hip, [(outward, 0), (outward, 1), *((depth, level) for level in bend.levels)],
                 lambda points: min(depth(points).min(), outward(points).min()) >= -1e-6, weigh)


def bend_joints(limbs, offsets, bridges):
    """Move the ends of rigid limbs into joint meshes.

    `limbs` is {bone: mesh}, `offsets` {bone: joint offset from the parent} and `bridges` {bone:
    [(material, [three (bone, vertex)], uv)]} the triangles that already span a joint. Returns
    [(bone, vertices in the bone's space, strips, weights)].
    """
    out = []
    for bone in sorted(PARENT):
        offset, bend = np.asarray(offsets[bone], float), _Bend(bone, offsets)
        pieces = []  # (material, corner vertices, weights)
        # `limbs` keep their vertex numbers when an end is cut off.
        for record, corners, uv in bridges.get(bone, ()):
            verts, heights = [], []
            for (owner, vertex), at in zip(corners, uv):
                point = np.array([limbs[owner].verts[vertex]], float)
                if owner != bone:
                    point[:, :3] -= offset
                heights += list(bend.heights(point, owner != bone))
                verts.append(np.array([*point[0, :6], *at]))
            # Cut like the limbs, or gaps open along the shared edges.
            used = [v for corner in bend.cut(verts, [(0, 1, 2)], heights) for v in corner]
            pieces.append((record, np.array([verts[v] for v in used]), bend.weights([heights[v] for v in used])))
        if bend.child_bends:
            pieces += _take_end(limbs[bone], 0.0, bend, False)
        if bend.parent_bends:
            pieces += _take_end(limbs[PARENT[bone]], -offset, bend, True)
        if bone in KNEES:
            pieces += _take_hem(limbs[PARENT[bone]], offset, bend)
        if not pieces:
            continue
        rows, lines = {}, {}
        for record, verts, weights in pieces:
            line = [rows.setdefault((int(weight), *vertex), len(rows))
                    for weight, vertex in zip(weights, verts.astype("<f4").tolist())]
            lines.setdefault(bytes(record), []).extend(line)
        table = np.array(list(rows))
        out.append((bone, table[:, 1:].astype("<f4"),
                    [(bytearray(record), strip_of(line)) for record, line in lines.items()],
                    table[:, 0].astype(int)))
    return out


def joint_section(joints):
    """DOA2U section D for [(object, bone, offset from its parent, vertices, weights)]."""
    out = bytearray(4 * (len(joints) + 1))
    for k, (obj, bone, offset, verts, weights) in enumerate(joints):
        record = len(out)
        struct.pack_into("<I", out, 4 * k, record)
        out += bytes(12)
        out += bytes(-len(out) % 16)
        floats = len(out)
        out += np.eye(3, 4, dtype="<f4").repeat(2, axis=0).tobytes()
        out += struct.pack("<16f", 0, 0, 0, 1, *offset, 1, *offset, 1, 0, 0, 0, 1)
        index = bytearray()
        for weight in (ON_PARENT, *range(1, ON_PARENT)):
            members = np.flatnonzero(weights == weight)
            if not len(members):
                continue
            index += struct.pack("<I", weight)
            for vertex in members:
                position = verts[vertex, :3].astype(float)
                if weight == ON_PARENT:
                    position = position + offset  # stored in the parent's space
                out += struct.pack("<8f", *position, 1, *verts[vertex, 3:6], 0)
                index += struct.pack("<2I", 32 * vertex, 0xFFFFFFFF)
            index += struct.pack("<I", 0xFFFFFFFF)
        index += bytes(4)
        struct.pack_into("<2I4B", out, record, len(out), floats, obj, bone, WRIST.get(bone, PARENT[bone]), 1)
        out += index
    return bytes(out)
