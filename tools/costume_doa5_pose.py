# SPDX-License-Identifier: GPL-3.0-or-later
"""Hand, face and chest shapes for converted Dead or Alive 5 costumes.

DOA2U animates hands, eyes, mouth and chest with shape sets in the CAT: each
lists vertices of one rigid object and their positions for every shape. DOA5
moves the same parts with bones. For each host fighter this finds the DOA5 bone
poses that reproduce the host's stock shapes, then skins every converted
costume with them.

Hands: the DOA5 fingers first bend onto the stock hand's rest shape. The stock
hand splits into pieces that move rigidly through its shapes, each piece follows
the DOA5 bone most of it lands on, and each stock shape gives the finger turns
that best move the pieces there. Faces and chest start from DOA5's own bind
pose, which is neutral like the stock rest shape. Eyelids shut by DOA5's own
lid geometry, as far as the stock lids drop.
"""
from dataclasses import dataclass, field

try:
    import numpy as np
except ImportError:
    np = None

from costume_format import apv_sets, parse_xpr, require_numpy

HAND, EYES, MOUTH, CHEST = "hand", "eyes", "mouth", "chest"
FINGERS = ("Thumb", "Index", "Middle", "Ring", "Pinky")
# Face bones by the set that moves them: a face vertex belongs to only one of the two sets.
UPPER = ("eyelid", "eye_lower", "eyebrow", "forehead")
LOWER = ("jaw", "lip", "tongue", "cheek", "nose")
# Model units: a vertex that moves less is left out, and one under twice that moves less, so the
# CAT lists fewer vertices without a step in the surface.
STILL = {HAND: 5e-4, EYES: 1e-3, MOUTH: 1e-3, CHEST: 2e-3}


@dataclass
class Skin:
    """One rigid object of the converted model."""
    object: int        # its number in the XPR
    nodes: list        # node names the joint numbers index
    parent: list
    bind: object       # nodes x 4 x 4, row vectors, DOA5 bind space
    position: object   # N x 3, DOA5 bind space
    normal: object     # N x 3
    joint: object      # N x K
    weight: object     # N x K
    matrix: object     # 4 x 4 row-vector, DOA5 bind space -> DOA2U bone-local space
    fixed: object      # N bools: shared with another object, so it never moves
    local: object      # N x 6: the converter's position and normal in the bone's local space
    faces: object = None   # M x 3 triangles over these vertices: finds where the eyelids shut


def _rotations(r):
    """B x 3 rotation vectors -> B x 3 x 3 row-vector matrices."""
    angle = np.linalg.norm(r, axis=1)
    k = r / np.where(angle > 1e-12, angle, 1)[:, None]
    cross = np.zeros((len(r), 3, 3))
    cross[:, 0, 1], cross[:, 0, 2], cross[:, 1, 2] = -k[:, 2], k[:, 1], -k[:, 0]
    cross -= cross.transpose(0, 2, 1)
    s, c = np.sin(angle)[:, None, None], np.cos(angle)[:, None, None]
    return (np.eye(3) + s * cross + (1 - c) * cross @ cross).transpose(0, 2, 1)


def _vector(m):
    """Row-vector rotation matrix -> rotation vector."""
    m = m.T
    angle = np.arccos(np.clip((np.trace(m) - 1) / 2, -1, 1))
    axis = np.array([m[2, 1] - m[1, 2], m[0, 2] - m[2, 0], m[1, 0] - m[0, 1]])
    if angle < 1e-9:
        return axis / 2
    if angle > np.pi - 1e-4:
        return np.linalg.eigh((m + m.T) / 2)[1][:, -1] * angle
    return axis * angle / (2 * np.sin(angle))


class Rig:
    """Bones that bend one object, in the object's DOA2U space.

    Each bone turns by a rotation vector in bind axes, after its parent, about its own joint,
    and may slide by a vector in its parent's turned axes. Weight not on these bones stays put."""

    def __init__(self, names, parent, joint, weight, slide):
        self.names, self.parent = list(names), list(parent)  # parents come first
        self.joint = np.asarray(joint, float)
        self.weight = np.asarray(weight, float)
        self.slide = np.asarray(slide, bool)

    def frames(self, turn, move=None):
        """Per bone: rotation from bind, and where its joint goes."""
        local = _rotations(turn)
        rotation, joint = np.empty_like(local), np.empty_like(self.joint)
        for b, p in enumerate(self.parent):
            step = move[b] if move is not None else 0
            if p < 0:
                rotation[b] = local[b]
                joint[b] = self.joint[b] + step
            else:
                rotation[b] = local[b] @ rotation[p]
                joint[b] = joint[p] + (self.joint[b] - self.joint[p] + step) @ rotation[p]
        return rotation, joint

    def skin(self, points, weight, rotation, joint, normals=None):
        """Blend each point's bones (the rest of its weight stays put)."""
        shift = joint - np.einsum("bi,bij->bj", self.joint, rotation)
        still = 1 - weight.sum(1)
        blend = weight @ rotation.reshape(-1, 9)
        blend = blend.reshape(-1, 3, 3) + still[:, None, None] * np.eye(3)
        out = np.einsum("ni,nij->nj", points, blend) + weight @ shift
        if normals is None:
            return out
        n = np.einsum("ni,nij->nj", normals, blend)
        size = np.linalg.norm(n, axis=1, keepdims=True)
        return out, np.where(size > 1e-9, n / np.where(size > 0, size, 1), normals)


def _skew(a):
    out = np.zeros(a.shape + (3,))
    out[..., 0, 1], out[..., 0, 2], out[..., 1, 2] = -a[..., 2], a[..., 1], -a[..., 0]
    return out - np.swapaxes(out, -1, -2)


def _fit(rig, points, weight, blocks, penalty, turn, move, steps=10):
    """Levenberg-Marquardt over the rig's turns (and slides) so posed points meet their targets.

    blocks: (point numbers, targets, scale). penalty(turn, move) -> k x bones residuals, each
    bone's own. Each step turns a bone about its posed joint in world axes, which keeps the
    Jacobian of skinning plain."""
    count = len(rig.names)
    below = np.zeros((count, count))
    for b in range(count):
        k = b
        while k >= 0:
            below[k, b] = 1
            k = rig.parent[k]
    used = np.unique(np.concatenate([i for i, _, _ in blocks]))
    pts, w = points[used], weight[used]
    where = np.searchsorted(used, np.arange(len(points)))
    sliding = np.flatnonzero(rig.slide)

    def residual(turn, move):
        rotation, joint = rig.frames(turn, move)
        q = rig.skin(pts, w, rotation, joint)
        data = [((q[where[i]] - t) * s).ravel() for i, t, s in blocks]
        return np.concatenate(data + [penalty(turn, move).ravel()]), q, rotation, joint

    def update(turn, move, rotation, step):
        turn, move = turn.copy(), move.copy()
        spin = _rotations(step[:3 * count].reshape(count, 3))
        for b, p in enumerate(rig.parent):
            parent = rotation[p] if p >= 0 else np.eye(3)
            turn[b] = _vector(rotation[b] @ spin[b] @ parent.T)
            if rig.slide[b]:
                k = 3 * count + 3 * int(np.searchsorted(sliding, b))
                move[b] = move[b] + step[k:k + 3] @ parent.T
        return turn, move

    f, q, rotation, joint = residual(turn, move)
    cost, damping = f @ f, 1e-3
    for _ in range(steps):
        moved = np.einsum("ni,bij->nbj", pts, rotation) + (joint - np.einsum("bi,bij->bj", rig.joint, rotation))
        reach = w @ below.T                               # n x b: weight on each bone's subtree
        arm = np.einsum("nk,bk,nkj->nbj", w, below, moved) - reach[:, :, None] * joint[None]
        jac_turn = -_skew(arm)                            # n x b x 3 (position) x 3 (turn)
        rows = []
        for i, _, s in blocks:
            k = where[i]
            block = [jac_turn[k].transpose(0, 2, 1, 3).reshape(len(k) * 3, -1) * s]
            if len(sliding):
                slide = reach[k][:, sliding, None, None] * np.eye(3)
                block.append(slide.transpose(0, 2, 1, 3).reshape(len(k) * 3, -1) * s)
            rows.append(np.hstack(block))
        # Penalties are per bone (k x bones), so one nudge per axis finds every bone's slope.
        base = penalty(turn, move)
        parents = np.array([rotation[p] if p >= 0 else np.eye(3) for p in rig.parent])
        extra = np.zeros((base.shape[0], count, count * 3 + 3 * len(sliding)))
        on = np.arange(count)
        for axis in range(3):
            slope = (penalty(turn + 1e-6 * parents[:, :, axis], move) - base) / 1e-6
            extra[:, on, 3 * on + axis] = slope
            if len(sliding):
                slope = (penalty(turn, move + 1e-6 * parents[:, :, axis]) - base) / 1e-6
                extra[:, sliding, 3 * count + 3 * np.arange(len(sliding)) + axis] = slope[:, sliding]
        jac = np.vstack(rows + [extra.reshape(-1, extra.shape[2])])
        a, g = jac.T @ jac, jac.T @ f
        improved = False
        for _ in range(8):
            step = np.linalg.solve(a + damping * (np.diag(np.diag(a)) + 1e-12 * np.eye(len(a))), -g)
            t2, m2 = update(turn, move, rotation, step)
            f2, q2, r2, j2 = residual(t2, m2)
            if f2 @ f2 < cost:
                turn, move, f, q, rotation, joint, cost = t2, m2, f2, q2, r2, j2, f2 @ f2
                damping, improved = max(damping / 3, 1e-9), True
                break
            damping *= 4
        if not improved or np.abs(step).max() < 1e-6:
            break
    return turn, move, cost


def _space(skin, mirror):
    """The skin's points, normals and node joints in its DOA2U space; mirrored like APV set 1."""
    m, t = skin.matrix[:3, :3], skin.matrix[3, :3]
    sign = np.array([-1.0, 1.0, 1.0]) if mirror else np.ones(3)
    points = (np.asarray(skin.position, float) @ m + t) * sign
    normals = (np.asarray(skin.normal, float) @ m) * sign
    joints = (np.asarray(skin.bind, float)[:, 3, :3] @ m + t) * sign
    return points, normals, joints, sign


def _rig(skin, joints, names, slide=()):
    """Rig over the named nodes the skin has. Returns None when no vertex follows them."""
    nodes = list(skin.nodes)

    def depth(n):
        k, d = nodes.index(n), 0
        while skin.parent[k] >= 0:
            k, d = skin.parent[k], d + 1
        return d
    found = sorted((n for n in names if n in nodes), key=depth)
    index = {n: i for i, n in enumerate(found)}
    columns = {}
    for i, n in enumerate(nodes):
        if n in index:
            columns[i] = index[n]
    joint_ids, weights = np.asarray(skin.joint, int), np.asarray(skin.weight, float)
    weight = np.zeros((len(joint_ids), len(found)))
    for node, column in columns.items():
        weight[:, column] += (weights * (joint_ids == node)).sum(1)
    if not found or not weight.any():
        return None
    first = {n: nodes.index(n) for n in found}
    parent = []
    for n in found:
        p = skin.parent[first[n]]
        while p >= 0 and nodes[p] not in index:
            p = -1  # a parent outside the rig stays put, so the bone hangs from nothing that moves
        parent.append(index[nodes[p]] if p >= 0 else -1)
    if any(p >= b for b, p in enumerate(parent)):
        raise ValueError("rig bones must follow their parents")
    return Rig(found, parent, joints[[first[n] for n in found]], weight,
               [any(w in n for w in slide) for n in found])


def _hand_names(nodes, side):
    """Finger bones, root to tip. Most fighters number them 1 to 3; some 4 to 6."""
    out = []
    for finger in FINGERS:
        stem = f"OPT_Hand_{side}_{finger}"
        out += sorted({n for n in nodes if n.startswith(stem) and n[len(stem):].isdigit()},
                      key=lambda n: int(n[len(stem):]))
    return out


def _stock(template, xpr, k):
    """Stock set k: the object's rest points (all of them) and every shape, as the CAT stores them."""
    mesh, flip, listed, shapes, _, _ = apv_sets(template)[k]
    n, at = parse_xpr(xpr)[3][mesh].slots[0][:2]
    rest = np.frombuffer(xpr, "<f4", n * 8, at).reshape(n, 8)[:, :3].astype(float)
    if flip:
        rest = rest * (-1, 1, 1)
    out = np.repeat(rest[None], len(shapes), 0)
    for s, p in enumerate(shapes):
        out[s, listed] = p
    moving = np.zeros(n, bool)
    moving[listed] = True
    return rest, out, moving


def _nearest(ref, points):
    """Index of the closest ref point for each point (blocked)."""
    out = np.empty(len(points), int)
    for start in range(0, len(points), 512):
        chunk = points[start:start + 512]
        d = ((chunk[:, None, :] - ref[None]) ** 2).sum(2)
        out[start:start + len(chunk)] = d.argmin(1)
    return out


def _finger_axes(rig):
    """Per bone: its direction, and the axis that curls it toward the palm (DOA2U palms face down)."""
    along = np.zeros_like(rig.joint)
    for b, p in enumerate(rig.parent):
        children = [c for c, q in enumerate(rig.parent) if q == b]
        if children:
            along[b] = rig.joint[children[0]] - rig.joint[b]
        else:
            along[b] = rig.joint[b] - rig.joint[p]
    along /= np.linalg.norm(along, axis=1, keepdims=True)
    palm = np.array([0.0, -1.0, 0.0])
    curl = np.cross(along, palm)
    curl /= np.maximum(np.linalg.norm(curl, axis=1, keepdims=True), 1e-9)
    return along, curl


def _hand_penalty(rig, start):
    """Fingers curl about one axis and barely twist; thumbs move more freely. `start` is each
    bone's curl before these turns, for the curl limits."""
    along, curl = _finger_axes(rig)
    thumb = np.array(["Thumb" in n for n in rig.names])
    twist_weight, side_weight = np.where(thumb, 0.004, 0.02), np.where(thumb, 0.002, 0.008)
    limit_weight = np.where(thumb, 0.0, 0.05)

    def penalty(turn, move):
        twist = (turn * along).sum(1)
        flex = (turn * curl).sum(1)
        side = turn - twist[:, None] * along - flex[:, None] * curl
        total = flex + start
        return np.stack([twist_weight * twist, side_weight * np.linalg.norm(side + 1e-12, axis=1),
                         limit_weight * (np.minimum(total + 0.25, 0) + np.maximum(total - 1.9, 0))])
    return penalty


def _transfer(points, weight, targets, count=4):
    """Weights for targets from the nearest points, by inverse distance."""
    out = np.zeros((len(targets), weight.shape[1]))
    for start in range(0, len(targets), 512):
        chunk = targets[start:start + 512]
        d = np.sqrt(((chunk[:, None, :] - points[None]) ** 2).sum(2))
        near = np.argsort(d, 1)[:, :count]
        w = 1 / (np.take_along_axis(d, near, 1) + 1e-4)
        out[start:start + len(chunk)] = (weight[near] * w[:, :, None]).sum(1) / w.sum(1, keepdims=True)
    return out


def _local(rig, rotation, joint):
    """Frames back to turns and slides, so another costume's rig can take them."""
    turn, move = np.zeros_like(rig.joint), np.zeros_like(rig.joint)
    for b, p in enumerate(rig.parent):
        parent = rotation[p] if p >= 0 else np.eye(3)
        turn[b] = _vector(rotation[b] @ parent.T)
        start = joint[p] if p >= 0 else 0
        offset = rig.joint[b] - (rig.joint[p] if p >= 0 else 0)
        move[b] = (joint[b] - start) @ parent.T - offset
    return turn, move


def _kabsch(a, b):
    """Row-vector rotation and shift that best take points a onto b."""
    ca, cb = a.mean(0), b.mean(0)
    u, _, vt = np.linalg.svd((a - ca).T @ (b - cb))
    d = np.sign(np.linalg.det(u @ vt))
    r = u @ np.diag([1, 1, d]) @ vt
    return r, cb - ca @ r


def _same(shapes):
    """For each shape, the first shape equal to it, so equal stock shapes stay equal (and the
    CAT stores them once)."""
    out = list(range(len(shapes)))
    for s in range(len(shapes)):
        for t in range(s):
            if out[t] == t and np.abs(shapes[s] - shapes[t]).max() < 1e-6:
                out[s] = t
                break
    return out


def _segments(shapes, moving, count=24, rounds=20):
    """Split the moving vertices into pieces that move rigidly through all shapes; -1 elsewhere."""
    rest = shapes[0]
    idx = np.flatnonzero(moving)
    track = (shapes[:, idx] - rest[idx]).transpose(1, 0, 2).reshape(len(idx), -1)
    feature = np.hstack([track, 0.3 * rest[idx]])
    rng = np.random.default_rng(0)
    centers = [feature[0]]
    far = ((feature - centers[0]) ** 2).sum(1)
    for _ in range(min(count, len(idx)) - 1):
        centers.append(feature[rng.choice(len(idx), p=far / far.sum())] if far.sum() > 0 else feature[0])
        far = np.minimum(far, ((feature - centers[-1]) ** 2).sum(1))
    label = np.argmin([((feature - c) ** 2).sum(1) for c in centers], 0)
    for _ in range(rounds):
        groups = [g for g in np.unique(label) if (label == g).sum() >= 3]
        error = np.zeros((len(groups), len(idx)))
        for k, g in enumerate(groups):
            mine = idx[label == g]
            for s in range(len(shapes)):
                r, t = _kabsch(rest[mine], shapes[s, mine])
                error[k] += ((rest[idx] @ r + t - shapes[s, idx]) ** 2).sum(1)
        new = np.array(groups)[error.argmin(0)]
        if (new == label).all():
            break
        label = new
    out = np.full(len(rest), -1)
    out[idx] = np.unique(label, return_inverse=True)[1].ravel()
    return out


@dataclass
class Solution:
    """Bone turns that make each stock shape, for one set of one host."""
    names: list
    turn: object       # shapes x bones x 3
    move: object       # shapes x bones x 3
    error: list = field(default_factory=list)  # per shape: (rms, max) of the solved stock vertices, model units


def _register_hand(rig, points, whole, target, rounds=8):
    """Bend the DOA5 fingers onto the stock hand's rest shape: each finger point to the nearest
    stock point, and each moving stock point to the nearest finger point."""
    count = len(rig.names)
    turn, move = np.zeros((count, 3)), np.zeros((count, 3))
    penalty = _hand_penalty(rig, np.zeros(count))
    source = np.flatnonzero(rig.weight.sum(1) > 0.3)
    for _ in range(rounds):
        rotation, joint = rig.frames(turn, move)
        posed = rig.skin(points[source], rig.weight[source], rotation, joint)
        ahead, back = _nearest(whole, posed), _nearest(posed, target)
        blocks = [(source, whole[ahead], 1 / np.sqrt(len(source))),
                  (source[back], target, 1 / np.sqrt(len(target)))]
        turn, move, _ = _fit(rig, points, rig.weight, blocks, penalty, turn, move, steps=4)
    return turn


def _solve_hand(rig, points, rest, shapes, moving):
    count = len(rig.names)
    # Turns do not depend on size, so match the stock hand's size about the wrist first.
    fingers = rig.weight.sum(1) > 0.3
    reach = np.quantile(np.linalg.norm(shapes[:, moving], axis=2), 0.98, axis=1).max()
    size = reach / np.quantile(np.linalg.norm(points[fingers], axis=1), 0.98)
    rig, points = Rig(rig.names, rig.parent, rig.joint * size, rig.weight, rig.slide), points * size
    turn = _register_hand(rig, points, rest, rest[moving])
    rotation, joint = rig.frames(turn)
    posed = rig.skin(points, rig.weight, rotation, joint)
    # Each stock piece that moves rigidly follows the DOA5 bone most of it lands on.
    near = _transfer(posed, rig.weight, rest)
    near = np.hstack([near, 1 - near.sum(1, keepdims=True)])
    pieces = _segments(shapes, moving)
    owner = np.full(len(rest), count)
    votes = np.array([near[pieces == piece].sum(0) for piece in range(pieces.max() + 1)])
    for piece, vote in enumerate(votes):
        owner[pieces == piece] = vote.argmax()
    # Two fingers that move alike can share a piece; a bone left without one may take the points
    # of such a piece that land nearer to it, if that fits the stock shape that moves most better.
    split = owner.copy()
    for bone in range(count):
        if (owner == bone).any():
            continue
        for piece in np.flatnonzero(votes[:, bone] >= 0.25 * votes.sum(1)):
            mine = np.flatnonzero(pieces == piece)
            split[mine[near[mine, bone] > near[mine, owner[mine]]]] = bone
    _, curl = _finger_axes(rig)
    start = (turn * curl).sum(1)

    def rigged(owner):
        weight = np.zeros((len(rest), count + 1))
        weight[np.arange(len(rest)), owner] = 1
        # Joints may slide while fitting the stock hand, so its other proportions do not bend the turns.
        stock = Rig(rig.names, rig.parent, joint, weight[:, :count], np.ones(count, bool))
        hand = _hand_penalty(stock, start)
        return stock, lambda t, m: np.vstack([hand(t, m), 0.3 * m.T])

    def cost(owner, s):
        stock, penalty = rigged(owner)
        every = np.flatnonzero(stock.weight.sum(1) > 0)
        zero = np.zeros((count, 3))
        return _fit(stock, rest, stock.weight, [(every, shapes[s][every], 1 / np.sqrt(len(every)))], penalty, zero,
                    zero, steps=10)[2]
    if (split != owner).any():
        most = int(np.linalg.norm(shapes - rest, axis=2).sum(1).argmax())
        if cost(split, most) < cost(owner, most):
            owner = split
    stock, penalty = rigged(owner)
    weight = stock.weight
    out = Solution(rig.names, np.zeros((len(shapes), count, 3)), np.zeros((len(shapes), count, 3)))
    every = np.flatnonzero(weight.sum(1) > 0)
    same = _same(shapes)
    for s in range(len(shapes)):
        if same[s] != s:
            out.turn[s], out.move[s] = out.turn[same[s]], out.move[same[s]]
            out.error.append(out.error[same[s]])
            continue
        t, m = np.zeros((count, 3)), np.zeros((count, 3))
        if s:
            t, m, _ = _fit(stock, rest, weight, [(every, shapes[s][every], 1 / np.sqrt(len(every)))], penalty, t, m,
                           steps=10)
        r, j = stock.frames(t, m)
        miss = np.linalg.norm(stock.skin(rest, weight, r, j) - shapes[s], axis=1)[moving]
        out.error.append((float(np.sqrt((miss ** 2).mean())), float(miss.max())))
        r, j = stock.frames(t)
        out.turn[s], out.move[s] = _local(rig, np.einsum("bij,bjk->bik", rotation, r), j)
    return out


def _face_names(nodes, words):
    return [n for n in dict.fromkeys(nodes) if n.startswith("OPT_Face_") and any(w in n[9:] for w in words)]


def _solve_still(rig, points, rest, shapes, moving, turn_cost, slide_cost, dropping=None, steps=10):
    """Bones that start from DOA5's bind pose: the stock vertices take the nearest DOA5 weights
    and each shape gives the turns and slides that best move them.

    `dropping` marks the DOA5 points that open downward (a jaw, an upper lid). Stock points that
    move down take weights only from them, and the rest only from the others: nearest points
    would mix the two lips, or the two lids, where they meet."""
    count = len(rig.names)
    weight = _transfer(points, rig.weight, rest)
    if dropping is not None and dropping.any() and (~dropping).any():
        down = (shapes[:, :, 1] - rest[:, 1]).min(0) < -0.001
        near = np.linalg.norm(points[dropping][_nearest(points[dropping], rest)] - rest, axis=1) < 0.01
        down &= near & moving
        weight[down] = _transfer(points[dropping], rig.weight[dropping], rest[down])
        lip = near & ~down
        weight[lip] = _transfer(points[~dropping], rig.weight[~dropping], rest[lip])
    stock = Rig(rig.names, rig.parent, rig.joint, weight, rig.slide)
    every = np.flatnonzero(weight.sum(1) > 1e-3)

    def penalty(t, m):
        return np.vstack([turn_cost * t.T, slide_cost * m.T])
    out = Solution(rig.names, np.zeros((len(shapes), count, 3)), np.zeros((len(shapes), count, 3)))
    same = _same(shapes)
    for s in range(len(shapes)):
        if same[s] != s:
            out.turn[s], out.move[s] = out.turn[same[s]], out.move[same[s]]
            out.error.append(out.error[same[s]])
            continue
        t, m = np.zeros((count, 3)), np.zeros((count, 3))
        if s and len(every):
            t, m, _ = _fit(stock, rest, weight, [(every, shapes[s][every], 1 / np.sqrt(len(every)))], penalty, t, m,
                           steps=steps)
        r, j = stock.frames(t, m)
        miss = np.linalg.norm(stock.skin(rest, weight, r, j) - shapes[s], axis=1)[moving]
        out.error.append((float(np.sqrt((miss ** 2).mean())), float(miss.max())) if len(miss) else (0.0, 0.0))
        out.turn[s], out.move[s] = t, m
    return out


def _rims(points, faces):
    """Vertex pairs on the open edges of a mesh, with vertices at one place counted as one."""
    _, group = np.unique(np.round(points / 1e-5).astype(np.int64), axis=0, return_inverse=True)
    group = group.ravel()
    corners = group[np.asarray(faces, int)]
    edges = np.sort(np.concatenate([corners[:, [0, 1]], corners[:, [1, 2]], corners[:, [2, 0]]]), 1)
    edges, count = np.unique(edges, axis=0, return_counts=True)
    first = np.zeros(group.max() + 1, int)
    first[group] = np.arange(len(group))
    return first[edges[count == 1]]


def _close_angle(rig, points, faces, lid):
    """How far the DOA5 upper lid turns about the eye to shut it: from its free edge down to the
    lower rim of the eye's opening, measured in the middle of the eye, plus a little overlap."""
    joint = rig.joint[lid]
    on = rig.weight[:, lid]
    if not (on > 0.8).any():
        return None
    radius = np.median(np.linalg.norm(points[on > 0.8] - joint, axis=1))
    rel = points - joint
    middle = ((np.abs(rel[:, 0]) < 0.4 * radius) & (rel[:, 2] > 0)
              & (np.linalg.norm(rel, axis=1) < 1.6 * radius))
    rim = _rims(points, faces)
    rim = rim[middle[rim].all(1)]
    upper = np.unique(rim[(on[rim] > 0.5).all(1)])
    lower = np.unique(rim[(on[rim] < 0.5).all(1)])
    lower = lower[rel[lower, 1] < 0]
    if not len(lower):  # the lower lid joins the socket without an open edge: take its top
        lower = np.flatnonzero(middle & (on < 0.2) & (rel[:, 1] < 0))
    if not len(upper) or not len(lower):
        return None
    angle = np.arctan2(rel[:, 1], rel[:, 2])
    floor = angle[lower].max()
    # A lid shell may also have an edge below, behind the lower lid; the one that shuts is above.
    edge = angle[upper][angle[upper] > floor]
    return edge.min() - floor + np.radians(3) if len(edge) else None


def _close_lids(rig, points, faces, solution, rest, shapes):
    """The stock shape whose lid drops furthest shuts that eye, so it turns the DOA5 lid all the
    way; other shapes turn it by how far their lid drops against that one. The fitted lid turns
    are dropped: DOA5 lids are shells about the eye that stock lids do not map onto."""
    for b, name in enumerate(rig.names):
        if not name.endswith("eyelid"):
            continue
        full = _close_angle(rig, points, faces, b) if faces is not None else None
        side = np.sign(rest[:, 0]) == np.sign(rig.joint[b, 0])
        drop = np.maximum(-(shapes[:, side, 1] - rest[side, 1]).min(1), 0) if side.any() else np.zeros(len(shapes))
        if full is None or drop.max() < 0.004:
            continue
        solution.turn[:, b] = 0
        solution.turn[:, b, 0] = drop / drop.max() * full


# Solved stock shapes, by what they depend on: the stock set and the DOA5 bones' places.
_SOLVED = {}
SETS = (HAND, HAND, EYES, MOUTH, CHEST)
SET_BONE = (11, 5, 1, 1, 0)
REUSE = 0.005  # model units: a skeleton this close to a solved one takes its turns
ALIKE = 5e-4  # model units: shapes this close are stored as one


def _key(rig, kind, shapes):
    names = tuple(n.replace("Left", "Right") for n in rig.names)
    # Sets 0 and 1 often hold the same stock hand in another vertex order.
    tracks = np.unique(np.round(shapes, 5).transpose(1, 0, 2).reshape(shapes.shape[1], -1), axis=0)
    return kind, names, shapes.shape, hash(tracks.tobytes())


def _solved(kind, rig, points, faces, rest, shapes, moving):
    """The cached solution of the nearest skeleton within REUSE, or a new one. A fighter's
    costumes share bones but place them a little differently; turns carry over between them."""
    found = _SOLVED.setdefault(_key(rig, kind, shapes), [])
    for joints, solution in found:
        if np.abs(joints - rig.joint).max() < REUSE:
            return solution
    if kind == HAND:
        solution = _solve_hand(rig, points, rest, shapes, moving)
    elif kind == EYES:
        solution = _solve_still(rig, points, rest, shapes, moving, 0.003, 0.05, _bones(rig, ("eyelid",)))
        _close_lids(rig, points, faces, solution, rest, shapes)
    elif kind == MOUTH:
        solution = _solve_still(rig, points, rest, shapes, moving, 0.003, 0.05,
                                _bones(rig, ("jaw", "lip_lower", "tongue")))
    else:
        solution = _solve_still(rig, points, rest, shapes, moving, 0.003, 0.05)
    found.append((rig.joint.copy(), solution))
    return solution


def _bones(rig, words):
    """Points that mostly follow the named bones."""
    columns = [b for b, n in enumerate(rig.names) if any(w in n for w in words)]
    return rig.weight[:, columns].sum(1) > 0.5


def _set_rig(skin, k, joints):
    if SETS[k] == HAND:
        return _rig(skin, joints, _hand_names(skin.nodes, "Right" if k == 0 else "Left"))
    if SETS[k] == CHEST:
        return _rig(skin, joints, [n for n in dict.fromkeys(skin.nodes) if n.startswith("OPT_Breast_")], slide=("",))
    words = UPPER if SETS[k] == EYES else LOWER
    return _rig(skin, joints, _face_names(skin.nodes, words),
                slide=("eyebrow", "forehead", "lip", "cheek", "nose", "eye_lower", "tongue"))


def _posed(skin, k, template, stock_xpr):
    """Every shape of set k for this skin, as the CAT stores them: shapes x N x 6. None when
    DOA5 has no bones for it or the stock set does not move."""
    mirror = k == 1
    points, _, joints, sign = _space(skin, mirror)
    local = np.asarray(skin.local, float) * np.concatenate([sign, sign])
    rest, shapes, moving = _stock(template, stock_xpr, k)
    rig = _set_rig(skin, k, joints)
    if rig is None or len(shapes) < 2 or not moving.any():
        return None, len(shapes)
    solution = _solved(SETS[k], rig, points, skin.faces, rest, shapes, moving)
    if [n.replace("Left", "Right") for n in solution.names] != [n.replace("Left", "Right") for n in rig.names]:
        raise ValueError("solved bones differ from the costume's")
    out = np.empty((len(shapes), len(points), 6))
    for s in range(len(shapes)):
        rotation, joint = rig.frames(solution.turn[s], solution.move[s])
        moved, normal = rig.skin(points, rig.weight, rotation, joint, local[:, 3:])
        out[s] = np.hstack([local[:, :3] + moved - points, normal])
    # Vertices at one place move as one, or the surface cracks.
    _, group = np.unique(np.round(np.asarray(skin.position, float) / 1e-5).astype(np.int64), axis=0,
                         return_inverse=True)
    group = group.ravel()
    size = np.bincount(group)
    for s in range(len(shapes)):
        mean = np.zeros((len(size), 6))
        np.add.at(mean, group, out[s])
        out[s] = mean[group] / size[group, None]
    out[:, :, 3:] /= np.maximum(np.linalg.norm(out[:, :, 3:], axis=2, keepdims=True), 1e-9)
    if SETS[k] == CHEST:
        # Never bounce harder than the stock chest.
        most = np.linalg.norm(shapes - rest, axis=2).max(1)
        have = np.linalg.norm(out[:, :, :3] - local[:, :3], axis=2).max(1)
        scale = np.minimum(1, most / np.maximum(have, 1e-9))[:, None, None]
        out[:, :, :3] = local[:, :3] + scale * (out[:, :, :3] - local[:, :3])
    if skin.fixed is not None:
        out[:, np.asarray(skin.fixed, bool)] = local[np.asarray(skin.fixed, bool)]
    # A shape that barely differs from an earlier one takes its values: the CAT stores it once.
    for s in range(1, len(shapes)):
        for t in range(s):
            if np.abs(out[s, :, :3] - out[t, :, :3]).max() < ALIKE:
                out[s] = out[t]
                break
    return out, len(shapes)


def _static(skin, k, count):
    sign = np.array([-1.0, 1.0, 1.0]) if k == 1 else np.ones(3)
    first = np.asarray(skin.local, float)[:1, :3] * sign
    return np.array([0]), np.repeat(first[None], count, 0) + 0.0


def morph_sets(skins, host, template, stock_xpr):
    """APV sets for a converted costume, like costume_doa4.morph_sets: [(object, with 0x80000000 on
    set 1; vertex numbers; poses shapes x vertices x 6 for hands, x 3 for face and chest)].

    skins: {0: chest, 1: head, 5: left hand, 11: right hand}. `host` names the fighter in errors;
    the stock shapes come from `template` and `stock_xpr`. Shape 0 holds the rest pose, which for
    hands differs from the skin's `local`: write it back into the object's vertices. Set 1 is
    mirrored in X, as the CAT stores it. Only vertices that move are listed."""
    require_numpy()
    out, head = [], {}
    count = len(apv_sets(template))
    if count > len(SETS):
        raise ValueError(f"{host}: {count} shape sets, expected at most {len(SETS)}")
    for k in range(count):
        bone = SET_BONE[k]
        if bone not in skins:
            raise ValueError(f"{host}: no object for shape set {k} (bone {bone})")
        skin = skins[bone]
        flag = 0x80000000 if k == 1 else 0
        poses, count = _posed(skin, k, template, stock_xpr)
        if poses is None:
            out.append((skin.object | flag, *_static(skin, k, count)))
            continue
        width = 6 if SETS[k] == HAND else 3
        sign = np.array([-1.0, 1.0, 1.0]) if k == 1 else np.ones(3)
        base = np.asarray(skin.local, float)[None, :, :3] * sign
        motion = np.abs(poses[:, :, :3] - base).max(axis=(0, 2))
        # Fade out small motion, so leaving out the stillest vertices leaves no step in the surface.
        still = STILL[SETS[k]]
        poses[:, :, :3] = base + np.clip(motion / still - 1, 0, 1)[None, :, None] * (poses[:, :, :3] - base)
        if SETS[k] in (EYES, MOUTH):
            head[k] = (poses, np.where(motion > still, motion, 0))
            out.append(None)
            continue
        moving = np.flatnonzero(motion > still)
        out.append((skin.object | flag, moving, poses[:, moving, :width]))
    if head:
        # A head vertex may belong to only one of the two sets: the one that moves it most.
        order = sorted(head)
        best = np.array(order)[np.stack([head[k][1] for k in order]).argmax(0)]
        for k in order:
            poses, motion = head[k]
            moving = np.flatnonzero((motion > 0) & (best == k))
            if len(moving):
                out[k] = (skins[1].object, moving, poses[:, moving, :3])
            else:
                out[k] = (skins[1].object, *_static(skins[1], k, len(poses)))
    return out
