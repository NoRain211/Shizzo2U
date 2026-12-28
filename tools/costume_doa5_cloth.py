# SPDX-License-Identifier: GPL-3.0-or-later
"""Bone-chain physics (.mcl version 2) for converted DOA5 costumes.

DOA5 moves hair, skirts, sleeves and ribbons with `OPT_acs_*` nodes. Hair keeps
them as node chains; costumes list them flat under a `WGT_acs_*` node, and
the TMC's ACSCLS chunk links them. ACSCLS holds one group per chain set: a
header whose word at +0x90 is the static root node, a table of 160-byte rows
(the row's rest matrix relative to its parent row, then at word 34 its node
and at word 35 its parent row in the high half, or itself for a chain start),
and a table of 96-byte distance constraints (rest length, the two ends'
inverse-mass weights, stiffness, ends packed in word 20). A row whose weight
is zero in every constraint is pinned. Other group kinds, the per-group
parameters and the per-character PHYD collision file are not decoded, so each
chain's stiffness and bend limit come from its name, and the body capsules are
measured from the costume's body mesh.

The runtime (recomp-runtime/multi_cloth_chain.c) moves the dynamic nodes and
skins every vertex of the cloth objects with up to four node weights.
"""
import re
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_format import require_numpy

MAGIC, VERSION = b"MCL0", 2
HEAD, HIPS, CHEST = 1, 2, 0
ACSCLS = 16  # top-level chunk slot
# Runtime limits (multi_cloth_internal.h).
MAX_LAYERS, MAX_NODES, MAX_LINKS = 16, 1024, 8192
MAX_SLOT_NODES, MAX_SLOT_VERTICES, MAX_SLOT_WORK = 2048, 65536, 32768
MIN_LINK = 2e-3  # shorter dynamic links ride with their parent

# (stiffness toward the rest pose per frame, largest bend in degrees, side-link stiffness, node radius)
KINDS = {
    "hair": (0.10, 65.0, 0.12, 0.008),
    "bangs": (0.35, 25.0, 0.15, 0.006),
    "skirt": (0.42, 27.0, 0.30, 0.012),
    "ribbon": (0.05, 85.0, 0.0, 0.008),
    "stiff": (0.45, 15.0, 0.0, 0.008),
}
RIBBON = re.compile(r"himo|ribb|ribon|obi|tail|osage|bell|neckl|mafu|hane|string|tie|tassel|belt|chain|sash|rope|nawa"
                    r"|earing|earring|ring|sippo|tyou|fusa")
BANGS = re.compile(r"front|bang|maegami|mae")
STIFF = re.compile(r"hat|cap|head|neck|ear|horn|glass|crown|mask")
GRAVITY = -0.0030   # m per frame squared
DAMPING = 0.88      # velocity kept per frame
CARRY = {False: 0.85, True: 0.45}  # share of the chain root's motion added directly (body, head)
CROSS_STIFF = 0.04  # DOA5 constraint stiffness -> link stiffness per iteration
# Body capsules: the bone they follow, the joints at their ends (None for a sphere), default radius.
CAPSULES = ((6, 6, 7, 0.07), (7, 7, 3, 0.05), (12, 12, 13, 0.07), (13, 13, 9, 0.05), (8, 8, 4, 0.045), (4, 4, 5, 0.04),
            (14, 14, 10, 0.045), (10, 10, 11, 0.04), (HIPS, 6, 12, 0.10), (HIPS, HIPS, CHEST, 0.10),
            (CHEST, CHEST, HEAD, 0.10), (HEAD, HEAD, None, 0.09))
TORSO = (HIPS, CHEST, HEAD)
LEGS, ARMS = (6, 7, 3, 12, 13, 9), (8, 4, 5, 14, 10, 11)


def meets(anchor, bone):
    """False for a capsule that what hangs from the anchor bone does not reach, or that should not move it."""
    if anchor == HEAD:
        return bone not in LEGS and bone not in (4, 10)
    return not (anchor == HIPS or anchor in LEGS) or bone != HEAD and bone not in ARMS


def _acs(name):
    return name.startswith("OPT_acs_")


def _words(data, at, count):
    if at < 0 or at + 4 * count > len(data):
        raise ValueError("ACSCLS runs past the model")
    return struct.unpack_from(f"<{count}I", data, at)


def _table(data, at):
    """A chunk's child offsets, or a leaf's element count and data offset."""
    _, _, _, _, size, count, _, _, offsets = _words(data, at, 9)
    return count, offsets, size


def acs_groups(tmc):
    """(root, rows, parent rows, pinned, constraints) per ACSCLS chain group that has 160-byte rows."""
    from costume_doa5_data import Chunk
    top = Chunk(tmc.data, 0).children
    at = top[ACSCLS] if len(top) > ACSCLS else 0
    if not at or tmc.data[at:at + 7] != b"ACSCLS\0":
        return []
    data, out = tmc.data, []
    count, offsets, _ = _table(data, at)
    if not count:
        return []
    groups = at + _words(data, at + offsets, 1)[0]
    count, offsets, _ = _table(data, groups)
    for rel in _words(data, groups + offsets, count):
        g = groups + rel
        n, offsets, _ = _table(data, g)
        if offsets < 0x94:
            continue
        root = _words(data, g + 0x90, 1)[0]
        rows = cons = None
        for sub in _words(data, g + offsets, n):
            if not sub:
                continue
            k, start, size = _table(data, g + sub)
            if not k or (size - start) % k:
                continue
            stride = (size - start) // k
            if stride == 160 and rows is None:
                rows = np.array(_words(data, g + sub + start, 40 * k)).reshape(k, 40)
            elif stride == 96 and cons is None:
                cons = np.array(_words(data, g + sub + start, 24 * k), np.uint32).reshape(k, 24)
        if rows is None:
            continue
        node, prow = rows[:, 34], rows[:, 35] >> 16
        if (node >= len(tmc.nodes)).any() or (prow >= len(rows)).any() or root >= len(tmc.nodes):
            continue
        links, mass = [], np.zeros(len(rows))
        if cons is not None:
            f = cons.view("<f4")
            a, b = cons[:, 20] & 0xFFFF, cons[:, 20] >> 16
            ok = (a < len(rows)) & (b < len(rows))
            np.add.at(mass, a[ok], f[ok, 4])
            np.add.at(mass, b[ok], f[ok, 8])
            links = [(int(x), int(y), float(s)) for x, y, s in zip(a[ok], b[ok], f[ok, 12])]
        out.append((int(root), node.astype(int), prow.astype(int), mass == 0, links))
    return out


def chains(tmc):
    """({dynamic node: chain parent node}, [(node, node, DOA5 stiffness)] cross-chain links)."""
    parent, static, cross = {}, set(), []
    for root, node, prow, pinned, links in acs_groups(tmc):
        for r, i in enumerate(node.tolist()):
            if pinned[r]:
                static.add(i)
            else:
                parent[i] = root if prow[r] == r else int(node[prow[r]])
        for a, b, s in links:
            na, nb = int(node[a]), int(node[b])
            if parent.get(na) != nb and parent.get(nb) != na and parent.get(parent.get(nb)) != na \
                    and parent.get(parent.get(na)) != nb:
                cross.append((na, nb, s))
    # Chains ACSCLS does not describe here: OPT_acs nodes below another OPT_acs node, except roots.
    for i, name in enumerate(tmc.nodes):
        p = tmc.parent[i]
        if i not in parent and i not in static and p >= 0 and _acs(name) and _acs(tmc.nodes[p]) \
                and "root" not in name.lower() and name != "OPT_acs_ground":
            parent[i] = p
    # Whatever hangs below a moving node moves with it.
    changed = True
    while changed:
        changed = False
        for i in range(len(tmc.nodes)):
            if i not in parent and i not in static and tmc.parent[i] in parent:
                parent[i] = tmc.parent[i]
                changed = True
    # Break any loop so every chain reaches a static node.
    for i in list(parent):
        seen, k = set(), i
        while k in parent and k not in seen:
            seen.add(k)
            k = parent[k]
        if k in seen:
            del parent[k]
    return parent, cross


def dynamic_nodes(tmc):
    """Nodes the chain physics moves."""
    return set(chains(tmc)[0])


def kind_of(name, head):
    """Stiff accessories, ribbons, hair (bangs stiffer), and on a body anything else is a skirt."""
    low = name.lower()[8:] if _acs(name) else name.lower()
    if STIFF.search(low) and not RIBBON.search(low) and "hair" not in low:
        return "stiff"
    if RIBBON.search(low):
        return "ribbon"
    if head or "hair" in low or "fairfront" in low:  # DOA5 spells some hair chains so
        return "bangs" if BANGS.search(low) else "hair"
    return "skirt"


def _segment_distance(points, a, b):
    """How far each point is from a segment, and how far along it (0..1) its nearest point is."""
    ab = b - a
    t = np.clip(((points - a) @ ab) / max(ab @ ab, 1e-12), 0, 1)
    return np.linalg.norm(points - (a + t[:, None] * ab), axis=1), t


def body_capsules(rig):
    """(bone, p0, p1, (radius at p0, at p1)) per body capsule, ends in the bone's frame, radii fitted to
    the body's skin-tight vertices."""
    body = rig.body
    fold = rig.fold(body)
    loose = np.zeros(len(body.nodes), bool)
    loose[list(dynamic_nodes(body))] = True
    points, bones = [], []
    for part in body.parts:
        keep = (part.weight * loose[part.joint]).sum(1) == 0
        w = (fold[part.joint] * part.weight[:, :, None]).sum(1)[keep]
        points.append(rig.warp(part.position[keep], w))
        bones.append(w)
    points = np.concatenate(points) if points else np.zeros((0, 3))
    bones = np.concatenate(bones) if bones else np.zeros((0, 15))
    o2 = rig.origin2
    out = []
    for bone, start, end, radius in CAPSULES:
        a = np.array(o2[start], float)
        if bone == HEAD:
            a = a + (0.0, 0.085, 0.01)
        b = a.copy() if end is None else a + 0.65 * (o2[end] - a) if bone == CHEST else np.array(o2[end], float)
        near, t = _segment_distance(points[bones[:, bone] > 0.9], a, b)
        ends = [near[(t > 0) & (t < 0.5)], near[(t >= 0.5) & (t < 1)]]
        if bone in TORSO:
            fit = [np.percentile(near[(t > 0) & (t < 1)], 75)] * 2 if len(near) > 40 and bone != HEAD else [radius] * 2
        elif min(map(len, ends)) > 20:  # a limb tapers: its halves' radii belong to t = 1/4 and 3/4
            upper, lower = (np.percentile(half, 80) for half in ends)
            fit = [upper + (upper - lower) / 2, lower - (upper - lower) / 2]
        else:
            fit = [radius] * 2
        out.append((bone, a - o2[bone], b - o2[bone], tuple(np.clip(fit, 0.6 * radius, 1.6 * radius).tolist())))
    return out


def _quantize(weights):
    """Weights as bytes summing to 255."""
    raw = np.asarray(weights, float) * 255 / max(sum(weights), 1e-9)
    q = np.floor(raw).astype(int)
    for k in np.argsort(q - raw)[:255 - q.sum()]:
        q[k] += 1
    return q


class _Layer:
    """One model's chain nodes, parents first: static anchors and bones, then moving nodes."""

    def __init__(self, tmc, rig, head):
        self.tmc, self.head = tmc, head
        self.fold = rig.fold(tmc)
        self.placed = rig.place_nodes(tmc)[:, 3, :3]
        self.origin2 = rig.origin2
        self.parent, cross = chains(tmc)
        # A moving node on top of its parent cannot turn: it rides with the parent.
        self.alias = {}
        for i in sorted(self.parent, key=self._depth):
            if np.linalg.norm(self.placed[i] - self.placed[self._target(self.parent[i])]) < MIN_LINK:
                self.alias[i] = self.parent[i]
        self.cross = cross
        self.nodes, self.index = [], {}  # (source node or None, bone or None, moving)
        for i in sorted((i for i in self.parent if i not in self.alias), key=self._depth):
            p = self._target(self.parent[i])
            if p not in self.parent and ("node", p) not in self.index:
                self.index[("node", p)] = len(self.nodes)
                self.nodes.append((p, self._anchor_bone(p), False))
            self.index[("node", i)] = len(self.nodes)
            self.nodes.append((i, None, True))

    def _depth(self, i):
        d = 0
        while i in self.parent and d <= len(self.tmc.nodes):
            i, d = self.parent[i], d + 1
        return d

    def _target(self, i):
        while i in self.alias:
            i = self.alias[i]
        return i

    def _anchor_bone(self, i):
        return int((self.fold[i] + 1e-3 * (np.arange(15) == (HEAD if self.head else HIPS))).argmax())

    def node_of(self, i):
        """The moving layer node for a model node, or None."""
        k = self.index.get(("node", self._target(i)))
        return k if k is not None and self.nodes[k][2] else None

    def bone_node(self, bone):
        key = ("bone", bone)
        if key not in self.index:
            self.index[key] = len(self.nodes)
            self.nodes.append((None, bone, False))
        return self.index[key]

    def influences(self, joint, weight):
        """Up to four (layer node, weight) for one vertex: moving nodes, else the bones a node folds to."""
        acc = {}
        for j, w in zip(joint, weight):
            if w <= 0:
                continue
            k = self.node_of(int(j))
            if k is not None:
                acc[k] = acc.get(k, 0) + w
            else:
                for b in np.flatnonzero(self.fold[int(j)]):
                    n = self.bone_node(int(b))
                    acc[n] = acc.get(n, 0) + w * self.fold[int(j), b]
        top = sorted(acc.items(), key=lambda kv: -kv[1])[:4]
        return top or [(self.bone_node(HEAD if self.head else HIPS), 1.0)]


def _pack_layer(layer, pieces, capsules):
    tmc = layer.tmc
    # Weights first: they add the bone nodes they use.
    objects, vertices = bytearray(), 0
    for piece in pieces:
        held = getattr(piece, "held", None)
        rows = bytearray()
        for v in range(len(piece.position)):
            if held is not None and held[v] >= 0:
                top = [(layer.bone_node(int(held[v])), 1.0)]
            else:
                top = layer.influences(piece.joint[v], piece.weight[v])
            pad = 4 - len(top)
            rows += struct.pack("<3f3f4H4B", *piece.position[v], *piece.normal[v], *(n for n, _ in top), *[0] * pad,
                                *_quantize([w for _, w in top]), *[0] * pad)
        vertices += len(piece.position)
        objects += struct.pack("<HBBI", piece.object, piece.bone, 0, len(piece.position)) + rows
    rest = np.array([layer.origin2[bone] if source is None else layer.placed[source]
                     for source, bone, _ in layer.nodes], float)
    parent = [layer.index[("node", layer._target(layer.parent[source]))] if moving else 0xFFFF
              for source, _, moving in layer.nodes]
    # The first moving node under an anchor starts a chain; its index labels every node below.
    chain, depth, kinds = np.full(len(rest), -1), np.zeros(len(rest), int), {}
    for i, (source, _, moving) in enumerate(layer.nodes):
        if moving:
            p = parent[i]
            chain[i] = i if parent[p] == 0xFFFF else chain[p]
            depth[i] = depth[p] + 1
            kinds[i] = kind_of(tmc.nodes[source], layer.head)
    node_bytes = bytearray()
    for i, (source, bone, moving) in enumerate(layer.nodes):
        if moving:
            stiff, angle, _side, radius = KINDS[kinds[i]]
            anchor = parent[i]
            while parent[anchor] != 0xFFFF:
                anchor = parent[anchor]
            bone, local = layer.nodes[anchor][1], np.zeros(3)
            mask = sum(meets(bone, capsule[0]) << c for c, capsule in enumerate(capsules))
        else:
            stiff, angle, radius, mask = 0.0, 0.0, 0.0, 0
            local = rest[i] - layer.origin2[bone]
        node_bytes += struct.pack("<HBB3f3f3fI", parent[i], bone, int(moving), *rest[i], *local,
                                  stiff, np.radians(angle), radius, mask)
    links = {}
    for a, b, s in layer.cross:
        ka, kb = layer.node_of(a), layer.node_of(b)
        if ka is not None and kb is not None and ka != kb:
            links[(min(ka, kb), max(ka, kb))] = (float(np.linalg.norm(rest[ka] - rest[kb])), min(0.5, CROSS_STIFF * s))
    # Without DOA5's own cross links, neighbouring skirt panels and hair strands get side links.
    crossed = {chain[k] for pair in links for k in pair}
    linked = np.array([i for i in kinds if KINDS[kinds[i]][2] > 0 and chain[i] not in crossed], int)
    for i in linked:
        other = linked[(chain[linked] != chain[i]) & (depth[linked] == depth[i])
                       & np.array([kinds[j] == kinds[i] for j in linked], bool)]
        if not len(other):
            continue
        d = np.linalg.norm(rest[other] - rest[i], axis=1)
        k = int(d.argmin())
        if d[k] < 2.5 * np.linalg.norm(rest[i] - rest[parent[i]]):
            j = int(other[k])
            links.setdefault((min(i, j), max(i, j)), (float(d[k]), KINDS[kinds[i]][2]))
    links = sorted(links.items())[:MAX_LINKS]
    out = bytearray(struct.pack("<4I3fI", len(layer.nodes), len(links), len(capsules), len(pieces),
                                GRAVITY, DAMPING, CARRY[layer.head], 0))
    out += node_bytes
    for (a, b), (d, s) in links:
        out += struct.pack("<2H2f", a, b, d, s)
    for bone, p0, p1, radii in capsules:
        out += struct.pack("<B3x3f3f2f3f", bone, *p0, *p1, *radii, *layer.origin2[bone])
    out += objects
    return bytes(out), len(layer.nodes), len(kinds), vertices


def make_layers(pieces, rig, notes=None):
    """The .mcl bytes for the cloth objects, or b"" when there are none.

    Each piece is one cloth object: `object` (its XPR index), `bone` (the bone it is drawn with,
    vertices relative to that joint), `tmc`, `position`/`normal` (N x 3, host T-pose model space),
    `weight`/`joint` (N x K over the tmc's nodes), `head`, and optionally `held` (N bones, -1 for
    none) for corners a body object pins to one bone. Objects past the runtime's budget are left
    out (they hang rigidly on their bone) and named in `notes`."""
    require_numpy()
    if not pieces:
        return b""
    capsules = body_capsules(rig)
    groups = {}
    for piece in pieces:
        groups.setdefault(id(piece.tmc), []).append(piece)
    data, nodes, work, vertices = [], 0, 0, 0
    # Hair first (it is what moves most on screen), then the larger body layers.
    for mine in sorted(groups.values(), key=lambda g: (not g[0].head, -sum(len(p.position) for p in g))):
        layer = _Layer(mine[0].tmc, rig, bool(mine[0].head))
        mine = sorted(mine, key=lambda p: len(p.position))
        while mine and vertices + sum(len(p.position) for p in mine) > MAX_SLOT_VERTICES:
            dropped = mine.pop()
            if notes is not None:
                notes.append(f"rigid cloth object {dropped.object} ({len(dropped.position)} vertices)")
        if not mine:
            continue
        packed, count, moving, verts = _pack_layer(layer, mine, capsules)
        if len(data) == MAX_LAYERS or count > MAX_NODES or nodes + count > MAX_SLOT_NODES \
                or work + moving * len(capsules) > MAX_SLOT_WORK:
            if notes is not None:
                notes.append(f"rigid cloth layer of {count} nodes")
            continue
        data.append(packed)
        nodes, work, vertices = nodes + count, work + moving * len(capsules), vertices + verts
    if not data:
        return b""
    return struct.pack("<4s3I", MAGIC, VERSION, len(data), 0) + b"".join(data)
