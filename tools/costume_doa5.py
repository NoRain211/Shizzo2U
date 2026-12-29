# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 5 Last Round costume to DOA2U.

DOA5 skins one mesh to about 170 bones. DOA2U draws a rigid object for each of
its 15 body bones and a two-bone object for each joint. This splits the DOA5
mesh that way, moves it from DOA5's A-pose into the host fighter's own T-pose
skeleton, and packs it with the DOA4 converter's writers.
"""
from dataclasses import dataclass
import struct
import zlib

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa2_head import HEAD_PARTS, StockHead
from costume_doa4 import _halve_texture, fit_textures, make_cat, make_xpr, texture_bytes, verify_converted
from costume_doa4_rig import MEASURED_EYES, PARENT
from costume_doa4_x360 import Material, Mesh
from costume_doa5_cloth import dynamic_nodes, make_layers
from costume_doa5_data import read_dds
from costume_doa5_pose import Skin, morph_sets
from costume_format import require_numpy
from costume_materials import file_name, make_dds, texture_key

HEAD, HIPS, CHEST = 1, 2, 0
EYES = {"OPT_Face_l_eye": 17, "OPT_Face_r_eye": 21}
# DOA5 body bone number -> weights on DOA2U bones. 0..14 are the same bones with chest and hips swapped.
BODY_BONES = {**{b: {b: 1.0} for b in range(15)}, 0: {HIPS: 1.0}, 2: {CHEST: 1.0},
              15: {HEAD: 0.5, CHEST: 0.5}, 16: {CHEST: 0.5, HIPS: 0.5}, 17: {CHEST: 1.0}, 19: {CHEST: 1.0},
              18: {3: 1.0}, 20: {9: 1.0}}
# Limb bone -> the joint at its far end.
LIMB_END = {8: 4, 4: 5, 14: 10, 10: 11, 6: 7, 7: 3, 12: 13, 13: 9}
JOINTS = sorted(PARENT)
# DOA5's women measure about 1.2 times DOA2U's around the ribs, 1.17 around the upper arm, 1.3 around the forearm and
# 1.1 around the thigh, on the same joints: too heavy under a DOA2U head. The men match. Bone -> (girth, and where
# along the limb it starts, is full, and ends).
SLIM_HOSTS = {"aya", "cri", "hel", "kas", "kor", "lei", "tin"}
SLIM_TORSO = 0.88, (0.35, 0.55, 0.8, 1.0)  # between the leg joints and the shoulders
SLIM_LIMBS = {**dict.fromkeys((8, 14), (0.87, (0.0, 0.35, 1.0, 9.0))), **dict.fromkeys((4, 10), (0.87, (-9.0, 0.0, 0.5, 1.1))),
              **dict.fromkeys((6, 12), (0.9, (0.05, 0.35, 0.7, 1.0)))}
# Sweat overlays, depth-only copies, a costume's second state, the hair of a hat costume with the hat
# off, and a spare DOA5 parks above the head.
SKIPPED = ("sweat", "zdmodel", "disp1", "hair_a", "hairfront")
# What a hair model may call the head it hangs from.
HEAD_NODES = ("mot01_head", "opt_dummy_head", "opt_head_dummy", "wgt_hair")
# CRC-32 of the second color layers that only skin has: the sweat on each fighter's body.
SWEAT = {0x918E6B59, 0xED5C17C6, 0x3A4AF8C3, 0xA85B32B1, 0x4E6A9FD3, 0x1E30EBAC, 0x1E867C7F, 0x24023D7D, 0xB2CAB5E0,
         0xB4600AF9, 0xEA1DB7B5, 0x7953140D, 0x31E4DDF0, 0x1CF0D18B, 0x3B64EA98}
# Words of a material record.
ALPHA_CUT, DEPTH_WRITE, TWO_SIDED = 18, 24, 27
SOLID = 0.97
CLOTH_WEIGHT = 0.02
SHADOW_GRID = 0.012  # model units (meters)
JOINT_VERTICES = 12000  # about 40 bytes each, of the 768 KB a CAT may hold
TRIM_SIZE = 0.3  # meters
DRAW_TRIANGLES = 10000  # one takes 6 indices of the 65536 the runtime allows in a draw
CHEST_VERTICES = 4000  # moving ones: a chest covered in trim would leave no room for the hands
SPECULAR_SIZE = 512


def skipped(name, face=False):
    """True for an object the converted costume does not show. A face model carries optional glasses."""
    low = name.lower()
    return (any(word in low for word in SKIPPED) or "brk" in low and "nonebrk" not in low
            or face and ("glass" in low or "grass" in low))


def wet_cloth(model, part, color):
    """True for cloth whose alpha is how clear it gets when wet. DOA5 draws it solid while dry.
    Lace and nets also blend, but their threads are opaque; tights write no depth."""
    if not struct.unpack_from("<I", model.data, part.record + 4 * DEPTH_WRITE)[0]:
        return False
    form, width, height, blocks = read_dds(model.texture(color))
    if form != "DXT5":
        return False
    uv = np.floor(part.uv[part.faces].mean(1) * (width, height)).astype(int) % (width, height)
    alpha = dxt5_alpha(blocks, width, uv)
    return np.median(alpha) < 128 and np.percentile(alpha, 95) < 210


def dxt5_alpha(blocks, width, texels):
    """Alpha 0..255 at some (x, y) texels of a DXT5 image."""
    at = (texels[:, 1] // 4 * (width // 4) + texels[:, 0] // 4) * 16
    raw = np.frombuffer(blocks, np.uint8)
    low, high = raw[at].astype(int), raw[at + 1].astype(int)
    codes = sum(raw[at + 2 + k].astype(np.uint64) << np.uint64(8 * k) for k in range(6))
    code = (codes >> (3 * (texels[:, 1] % 4 * 4 + texels[:, 0] % 4)).astype(np.uint64) & np.uint64(7)).astype(int)
    seven = np.where(code == 0, low, np.where(code == 1, high, ((8 - code) * low + (code - 1) * high) // 7))
    five = np.select([code == 0, code == 1, code == 6, code == 7], [low, high, 0, 255],
                     ((6 - code) * low + (code - 1) * high) // 5)
    return np.where(low > high, seven, five)


def turn_between(a, b):
    """Row-vector rotation that takes direction a to direction b."""
    a, b = a / np.linalg.norm(a), b / np.linalg.norm(b)
    v = np.cross(a, b)
    k = np.array([[0, -v[2], v[1]], [v[2], 0, -v[0]], [-v[1], v[0], 0]])
    return (np.eye(3) + k + k @ k / (1 + a @ b)).T


def girth(at, size, span):
    """The scale at places along a limb: 1 outside the span, `size` in its middle part, smooth between."""
    start, full, last, end = span
    part = np.clip(np.minimum((at - start) / (full - start), (end - at) / (end - last)), 0, 1)
    return 1 - (1 - size) * part * part * (3 - 2 * part)


def fold(tmc, default=HIPS):
    """nodes x 15: how much each DOA5 node follows each DOA2U bone. Helper, cloth and face nodes
    follow the nearest body bone above them."""
    out = np.zeros((len(tmc.nodes), 15))
    for i in range(len(tmc.nodes)):
        k, steps = i, 0
        while not tmc.nodes[k].startswith(("MOT", "OPT_AS_Head")) and tmc.parent[k] >= 0 and steps < len(tmc.nodes):
            k, steps = tmc.parent[k], steps + 1
        name = tmc.nodes[k].replace("OPT_AS_Head", "MOT01_Head")  # one Hayabusa mask hangs beside the head
        for bone, weight in BODY_BONES.get(int(name[3:5]) if name[:3] == "MOT" else -1, {default: 1.0}).items():
            out[i, bone] = weight
    return out


class Rig:
    """Moves DOA5's bind pose into a host fighter's T-pose, hips at the origin.

    `offsets` are the host's joint positions from their parents and `eye` the left eye's from the
    head. Limbs turn and stretch onto the host's joints. The torso keeps DOA5's shape: its bones
    pivot at other heights than DOA2U's, so moving it pivot to pivot would squash it. `slim` gives it
    the girth of DOA2U's women."""

    def __init__(self, body, face, offsets, eye, slim=False):
        self.body, self.slim = body, slim
        at = {int(n[3:5]): body.bind[i][3, :3] for i, n in enumerate(body.nodes) if n.startswith("MOT")}
        missing = [b for b in range(15) if b not in at]
        if missing:
            raise ValueError(f"the costume has no body bones {missing}")
        self.origin5 = {b: at[{CHEST: 2, HIPS: 0}.get(b, b)] for b in range(15)}
        self.origin2 = {HIPS: np.zeros(3)}
        for bone in PARENT:
            self._place(bone, offsets)
        self.eye = np.array(eye, float)
        o5, o2 = self.origin5, self.origin2
        self.turn = {b: np.eye(3) for b in range(15)}
        for b, end in LIMB_END.items():
            self.turn[b] = turn_between(o5[end] - o5[b], o2[end] - o2[b])
        self.turn[5], self.turn[11] = self.turn[4], self.turn[10]
        for foot, toe in ((3, 18), (9, 20)):
            if toe in at:  # point the feet straight ahead
                flat = (at[toe] - at[foot]) * (1, 0, 1)
                self.turn[foot] = turn_between(flat, flat * (0, 0, 1))
        # How far the torso moves at the leg joints, the shoulders and, for the whole head, the eyes.
        rest = {b: o5[b] - o5[HIPS] for b in range(15)}
        self.levels = [(rest[6][1], abs(rest[6][0]), o2[6] - rest[6]), (rest[8][1], abs(rest[8][0]), o2[8] - rest[8])]
        source = face if face is not None else body
        eye5 = source.node("OPT_Face_l_eye")
        self.lift = o2[HEAD] - rest[HEAD]
        if eye5 is not None and source.node("MOT01_Head") is not None:
            seat = source.bind[eye5][3, :3] - source.bind[source.node("MOT01_Head")][3, :3]
            self.lift = o2[HEAD] + self.eye - rest[HEAD] - seat
            self.lift[0] = 0
        self.neck = rest[HEAD][1]

    def _place(self, bone, offsets):
        if bone not in self.origin2:
            self._place(PARENT[bone], offsets)
            self.origin2[bone] = self.origin2[PARENT[bone]] + offsets[bone]

    def _torso(self, p):
        (leg_y, leg_x, leg), (arm_y, arm_x, arm) = self.levels
        y = p[:, 1]
        up = np.clip((y - leg_y) / (arm_y - leg_y), 0, 1)[:, None]
        move = (1 - up) * leg + up * arm
        wide = np.clip(np.abs(p[:, 0]) / ((1 - up[:, 0]) * leg_x + up[:, 0] * arm_x), 0, 1)
        move[:, 0] *= np.sign(p[:, 0]) * wide  # the levels hold the left side, at positive x
        neck = np.clip((y - arm_y) / (self.neck - arm_y), 0, 1)[:, None]
        out = p + (1 - neck) * move + neck * self.lift
        if self.slim:
            size = girth((y - leg_y) / (arm_y - leg_y), *SLIM_TORSO)
            spine = np.clip(out[:, 1] / self.origin2[HEAD][1], 0, 1) * self.origin2[HEAD][2]
            out[:, 0] *= size
            out[:, 2] = spine + size * (out[:, 2] - spine)
        return out

    def warp(self, points, weights):
        """DOA5 bind-pose points, with weights on the 15 bones, in the host's T-pose."""
        out = np.zeros((len(points), 3))
        rest = points - self.origin5[HIPS]
        body = weights[:, [CHEST, HIPS]].sum(1, keepdims=True)
        if body.any():
            out += body * self._torso(rest)
        out += weights[:, HEAD:HEAD + 1] * (rest + self.lift)
        for b in range(3, 15):
            w = weights[:, b:b + 1]
            if not w.any():
                continue
            local = (points - self.origin5[b]) @ self.turn[b]
            if b in LIMB_END:
                end = LIMB_END[b]
                want = self.origin2[end] - self.origin2[b]
                have = (self.origin5[end] - self.origin5[b]) @ self.turn[b]
                along = local @ have / (have @ have)
                local += np.clip(along, 0, 1)[:, None] * (want - have)
                if self.slim and b in SLIM_LIMBS:
                    axis = (local @ want / (want @ want))[:, None] * want
                    local = axis + girth(along, *SLIM_LIMBS[b])[:, None] * (local - axis)
            out += w * (local + self.origin2[b])
        return out

    def rotate(self, normals, weights):
        out = sum(weights[:, b:b + 1] * (normals @ self.turn[b]) for b in range(15) if weights[:, b].any())
        size = np.linalg.norm(out, axis=1, keepdims=True)
        return np.where(size > 1e-6, out / np.where(size > 0, size, 1), (0, 1, 0))

    def shift(self, tmc):
        """What moves a hair or face model onto this body's head."""
        if tmc is self.body:
            return np.zeros(3)
        names = [n.lower() for n in tmc.nodes]
        node = next((names.index(n) for n in HEAD_NODES if n in names), None)
        if node is None:
            raise ValueError(f"model {tmc.name} has no head to hang from")
        return self.origin5[HEAD] - tmc.bind[node][3, :3]

    def fold(self, tmc):
        return fold(tmc, HIPS if tmc is self.body else HEAD)

    def place_nodes(self, tmc):
        """nodes x 4 x 4: the bind frames of a model's nodes in the host's T-pose."""
        weights, out = self.fold(tmc), tmc.bind.copy()
        out[:, 3, :3] = self.warp(tmc.bind[:, 3, :3] + self.shift(tmc), weights)
        for i, bone in enumerate(weights.argmax(1)):
            out[i, :3, :3] = tmc.bind[i, :3, :3] @ self.turn[int(bone)]
        return out


@dataclass
class Piece:
    """A cloth object for costume_doa5_cloth.make_layers."""
    object: int
    bone: int
    tmc: object
    position: object
    normal: object
    weight: object
    joint: object
    head: bool
    held: object  # per vertex, the bone a body object pins it to, or -1


@dataclass
class Look:
    """How a material draws."""
    model: int
    texture: int
    blend: bool
    cull: bool
    normal: int | None
    specular: int | None
    colors: tuple
    skin: bool = False
    tint: tuple | None = None  # what its texture's colors are multiplied by

    @property
    def image(self):
        return self.model, self.texture, self.tint


class Surface:
    """All of a costume's drawn vertices and triangles in one numbering, in the host's T-pose."""

    def __init__(self, models, rig, dynamic):
        self.models, self.rig, self.looks = models, rig, []
        self.paint = {}  # (model, texture) -> what each 4x4 block of its image is multiplied by, blocks x 3
        columns = {k: [] for k in ("local", "uv", "bones", "bind", "joint", "weight", "model", "loose", "eye")}
        faces, look_of, order, base, seen = [], [], [], 0, {}
        self.first_node = np.cumsum([0, *(len(m.nodes) for m in models)])
        width = max((p.weight.shape[1] for m in models for p in m.parts), default=1)
        for number, model in enumerate(models):
            folded, shift = rig.fold(model), rig.shift(model)
            loose = np.zeros(len(model.nodes), bool)
            loose[list(dynamic(model))] = True
            eye = np.zeros(len(model.nodes), int)
            for name, bone in EYES.items():
                if model.node(name) is not None:
                    eye[model.node(name)] = bone
            drawn = [p for p in model.parts if len(p.faces) and not skipped(p.object, model is not models[0])]
            # A second color layer is laid out for its own parts. Where others name it as their specular map it does
            # not fit them, and DOA5 seems to show it only on a soaked fighter.
            layers = {t[2] for p in drawn for t in [t for t in p.textures if t[1] == 0][1:]}
            for part in drawn:
                color = next((t[2] for t in part.textures if t[1] == 0), None)
                if color is None:
                    continue
                key = (number, part.buffer)
                if key not in seen:
                    seen[key] = base
                    bones = (folded[part.joint] * part.weight[:, :, None]).sum(1)
                    bones /= np.maximum(bones.sum(1, keepdims=True), 1e-9)
                    pad = ((0, 0), (0, width - part.weight.shape[1]))
                    bind = part.position + shift
                    size = np.linalg.norm(part.normal, axis=1, keepdims=True)
                    normal = part.normal / np.where(size > 0, size, 1)
                    columns["local"].append(np.hstack([rig.warp(bind, bones), rig.rotate(normal, bones)]))
                    columns["bind"].append(np.hstack([bind, normal]))
                    columns["uv"].append(part.uv)
                    columns["bones"].append(bones)
                    columns["joint"].append(np.pad(part.joint, pad) + self.first_node[number])
                    columns["weight"].append(np.pad(part.weight, pad))
                    columns["model"].append(np.full(len(bind), number))
                    columns["loose"].append((part.weight * loose[part.joint]).sum(1))
                    main = part.joint[np.arange(len(bind)), part.weight.argmax(1)]
                    columns["eye"].append(eye[main])
                    base += len(bind)
                faces.append(part.faces + seen[key])
                look_of.append(np.full(len(part.faces), self._look(number, model, part, color, layers)))
                order.append(np.full(len(part.faces), len(order)))
        if not faces:
            raise ValueError("the costume draws nothing")
        for name, rows in columns.items():
            setattr(self, name, np.concatenate(rows))
        self.faces, self.look, self.order = map(np.concatenate, (faces, look_of, order))
        used = np.unique(self.faces)
        # Vertices at one place are one corner of the surface: they must move alike.
        _, group = np.unique(np.round(self.bind[used, :3] * 1e5).astype(np.int64), axis=0, return_inverse=True)
        self.group = np.full(len(self.bind), -1)
        self.group[used] = group.ravel()
        count = np.maximum(np.bincount(group.ravel()), 1)
        shared = np.zeros((len(count), 15))
        np.add.at(shared, group.ravel(), self.bones[used])
        shared /= count[:, None]
        # A forearm turns with the hand along its length: leave most of it to twist_forearms.
        for arm, hand in ((4, 5), (10, 11)):
            on = shared[:, arm] > 0
            for other in (hand, PARENT[arm]):
                less = np.clip((shared[on, other] - 0.1) / 0.9, 0, 1)
                shared[on, arm] += shared[on, other] - less
                shared[on, other] = less
        self.bones[used] = shared[group.ravel()]

    def _look(self, number, model, part, color, layers):
        maps = {kind: next((t[2] for t in part.textures if t[1] == kind), None) for kind in (1, 2)}
        colors = struct.unpack_from("<12f", model.data, model.chunks["MtrCol"].children[part.words[1]])
        if maps[2] in layers:
            maps[2], colors = None, (*colors[:8], 0, 0, 0, colors[11])
        cull = not struct.unpack_from("<I", model.data, part.record + 4 * TWO_SIDED)[0]
        # DOA5 drops a cut-out's clear texels without blending; DOA2U only looks at alpha when it blends.
        cut = struct.unpack_from("<I", model.data, part.record + 4 * ALPHA_CUT)[0] != 0
        blend = cut or part.blend and not (number == 0 and wet_cloth(model, part, color))
        skin = any(zlib.crc32(model.texture(t[2])) in SWEAT
                   for t in [t for t in part.textures if t[1] == 0][1:])
        found = Look(number, color, blend, cull, maps[1], maps[2], colors, skin)
        if found not in self.looks:
            self.looks.append(found)
        return self.looks.index(found)


def pieces_of(corner, count):
    """The connected piece of each corner, from triangles over corners."""
    label = np.arange(count)
    while True:
        low = label.copy()
        np.minimum.at(low, corner.ravel(), np.repeat(label[corner].min(1), 3))
        low = low[low]
        if (low == label).all():
            return label
        label = low


def stiffen_trim(surface, faces):
    """Hang small loose pieces (petals, fur, lace) on one bone each, the ones that bend least first,
    until the joints fit the CAT. Returns how many."""
    s, count = surface, surface.group.max() + 1
    bones = np.zeros((count, 15))
    bones[s.group[faces]] = s.bones[faces]
    corner = s.group[faces]
    bending = ~((bones[corner].max(2) > SOLID) & (bones[corner].argmax(2) == bones[corner[:, :1]].argmax(2))).all(1)
    used = np.unique(faces[bending])
    excess = len(used) - JOINT_VERTICES
    if excess <= 0:
        return 0
    piece = pieces_of(corner, count)
    own = piece[s.group[used]]
    vertices = np.bincount(own, minlength=count)
    everyone = np.unique(faces)
    label = piece[s.group[everyone]]
    low, high = np.full((count, 3), np.inf), np.full((count, 3), -np.inf)
    np.minimum.at(low, label, s.local[everyone, :3])
    np.maximum.at(high, label, s.local[everyone, :3])
    total = np.zeros((count, 15))
    np.add.at(total, label, s.bones[everyone])
    share = total.max(1) / np.maximum(total.sum(1), 1e-9)
    trim = np.flatnonzero((vertices > 0) & (np.linalg.norm(high - low, axis=1) < TRIM_SIZE))
    trim = trim[np.argsort(-share[trim])]
    trim = trim[:np.searchsorted(np.cumsum(vertices[trim]), excess) + 1]
    chosen = everyone[np.isin(label, trim)]
    s.bones[chosen] = np.eye(15)[total[piece[s.group[chosen]]].argmax(1)]
    return len(trim)


def split_faces(surface, faces, cloth):
    """Give each triangle one owner: a bone (rigid), 100 + a joint, or -1 for cloth.

    Returns the owners, and per corner group the bone it must follow alone (or -1). Two objects
    that meet at a corner only stay closed when both hang that corner on the same bone."""
    group = surface.group
    count = group.max() + 1
    bones = np.zeros((count, 15))
    bones[group[group >= 0]] = surface.bones[group >= 0]
    corner = group[faces]
    solid = np.where(bones.max(1) > SOLID, bones.argmax(1), -1)
    own = solid[corner]
    rigid = (own[:, 0] >= 0) & (own == own[:, :1]).all(1)
    pair = np.stack([bones[:, a] + bones[:, PARENT[a]] for a in JOINTS], 1)
    fit = pair[corner].min(1)
    owner = np.where(rigid, own[:, 0], 100 + np.array(JOINTS)[fit.argmax(1)])
    owner[cloth] = -1

    uses = np.zeros((count, 101 + max(JOINTS)), bool)
    for k in range(3):
        uses[corner[~cloth, k], owner[~cloth]] = True
    held = np.full(count, -1)
    # Bones each object can hang a corner on: a rigid one its own, a joint either of its two.
    reach = np.zeros((uses.shape[1], 15), bool)
    for bone in range(15):
        reach[bone, bone] = True
    for a in JOINTS:
        reach[100 + a, [a, PARENT[a]]] = True
    met = uses.sum(1)
    for k in np.flatnonzero((met > 1) | (met > 0) & np.isin(np.arange(count), corner[cloth])):
        common = reach[uses[k]].all(0)
        if common.any():
            held[k] = np.where(common, bones[k], -1).argmax()
        else:  # three limbs meet: the strongest bone, and the others gap a little when they bend
            held[k] = bones[k].argmax()
    return owner, held


def twist_forearms(surface, faces, owner):
    """Rigid forearms as DOA2U has them: the wrist joint hangs on a copy of the forearm bone that turns
    with the hand. A piece that spans the forearm twists from the one to the other (owner 200 + bone), one
    at the wrist follows the copy alone (300 + bone), and one at the elbow the forearm.

    Changes `owner` and returns how far each corner group follows the copy."""
    corner = surface.group[faces]
    count = surface.group.max() + 1
    turn, place = np.zeros(count), np.zeros((count, 3))
    place[corner.ravel()] = surface.local[faces.ravel(), :3]
    for arm, hand in ((4, 5), (10, 11)):
        mine = np.flatnonzero(owner == arm)
        if not len(mine):
            continue
        wrist = np.unique(corner[owner == 100 + hand])
        rest = np.unique(corner[(owner != 100 + hand) & (owner != arm)])
        label = pieces_of(corner[mine], count)[corner[mine, 0]]
        half = (surface.rig.origin2[arm] + surface.rig.origin2[hand])[0] / 2
        for piece in np.unique(label):
            chosen = mine[label == piece]
            own = np.unique(corner[chosen])
            near, far = np.intersect1d(own, rest), np.intersect1d(own, wrist)
            if len(near) and len(far):
                owner[chosen] = 200 + arm
                up, down = (np.linalg.norm(place[own, None] - place[end][None], axis=2).min(1) for end in (near, far))
                turn[own] = up / np.maximum(up + down, 1e-9)
            elif len(far) or not len(near) and abs(place[own, 0].mean()) > abs(half):
                owner[chosen] = 300 + arm
    return turn


def strip_indices(faces):
    return np.hstack([faces, np.full((len(faces), 1), -1)]).ravel()


class Model:
    """What costume_doa4's writers read from a costume."""

    def __init__(self, name, rig, surface):
        self.name = name
        self.mesh, self.vertices, self.world = [], [], []
        self.high, self.joint, self.low, self.shadow, self.bone = {}, {}, {}, {}, {}
        self.twist = {}  # forearm -> the joint object that turns along it
        self.extra = {1: [], 9: []}
        self.textures, self.notes, self.reduced, self.shortened = {}, [], [], []
        self.origins = {b: rig.origin2[b] for b in range(15)}
        for bone, side in ((17, 1), (21, -1)):
            self.origins[bone] = rig.origin2[HEAD] + rig.eye * (side, 1, 1)
        # The DOA4 inputs its physics and morph readers walk: this costume has none.
        self.cats, self.entries, self.local = [], [], set()
        self.base, self.body_cat, self.head_cat, self.effect_pack = 1 << 30, b"", None, None
        self.opaque_eyes = False
        self.one_detail = True  # far away, the same objects draw, legs included
        self.surface = surface
        self.source = {}  # object -> its vertices' numbers in the surface
        self.look_texture = {}

    def add(self, bone, vertices, materials, weights=None):
        number = len(self.mesh)
        self.mesh.append(Mesh(None, weights, (), materials))
        self.vertices.append(np.ascontiguousarray(vertices, "<f4"))
        self.world.append(np.eye(4))
        self.bone[number] = bone
        return number

    def add_faces(self, bone, chosen, held=None, turn=None):
        """One object from numbered surface triangles. A joint's bone is its child side; `held` pins corners.
        `turn` makes a twisting forearm instead."""
        s = self.surface
        # DOA5's own order, opaque first: blended hair is listed from the inside out.
        blend = np.array([k.blend for k in s.looks])[s.look[chosen]]
        chosen = chosen[np.lexsort((s.order[chosen], blend))]
        faces, looks = s.faces[chosen], s.look[chosen]
        used, index = np.unique(faces, return_inverse=True)
        index = index.reshape(faces.shape)
        vertices = np.hstack([s.local[used, :3] - self.origins[bone], s.local[used, 3:], s.uv[used]])
        weights = None
        if held is not None:
            child, parent = s.bones[used, bone], s.bones[used, PARENT[bone]]
            child = np.where(child + parent > 1e-6, child / np.maximum(child + parent, 1e-6), 0.5)
            pin = held[s.group[used]]
            child = np.where(pin == bone, 1.0, np.where(pin >= 0, 0.0, child))
            weights = np.stack([child, 1 - child], 1)
        if turn is not None:
            weights = np.stack([1 - turn[s.group[used]], turn[s.group[used]]], 1)
        materials = []
        starts = np.flatnonzero(np.diff(looks, prepend=-1))
        starts = np.union1d(starts, np.arange(0, len(looks), DRAW_TRIANGLES))
        for start, stop in zip(starts, [*starts[1:], len(looks)]):
            look = int(looks[start])
            kind = s.looks[look]
            diffuse, specular = kind.colors[4:8], kind.colors[8:12]  # DOA2U draws all fighters with ambient 1
            if kind.specular is not None:  # its map carries the highlight
                specular = (0, 0, 0, specular[3])
            colors = (*(0.8 * c for c in diffuse[:3]), 1, 1, 1, 1, 1, *specular[:3], 1, max(specular[3], 0.0))
            materials.append(Material(strip_indices(index[start:stop]), self.texture(look), colors,
                                      kind.blend, kind.cull))
        number = self.add(bone, vertices, materials, weights)
        self.source[number] = used
        return number

    def texture(self, look):
        kind = self.surface.looks[look]
        if kind.image not in self.look_texture:
            self.look_texture[kind.image] = len(self.look_texture)
            image = diffuse_texture(self.surface.models[kind.model].texture(kind.texture))
            if kind.tint:
                paint = self.surface.paint.get((kind.model, kind.texture))
                tint = kind.tint if paint is None else np.array(kind.tint) * paint[:, None]
                image = (*image[:3], tinted(image[0], image[3], tint))
            self.textures[(0, self.look_texture[kind.image])] = image
        return self.look_texture[kind.image]


def diffuse_texture(dds):
    form, width, height, blocks = read_dds(dds)
    if form not in ("DXT1", "DXT5"):
        raise ValueError(f"unsupported texture format {form}")
    size = width * height // (2 if form == "DXT1" else 1)
    if len(blocks) < size:
        raise ValueError("cut short texture")
    return (12 if form == "DXT1" else 15), width, height, blocks[:size]


def tinted(fmt, blocks, tint):
    """DXT1 (12) or DXT5 (15) blocks with their colors multiplied by an RGB tint, or by one per block (blocks x 1 x 3)."""
    raw = np.frombuffer(blocks, np.uint8).reshape(-1, 8 if fmt == 12 else 16).copy()
    ends = raw[:, -8:-4].copy().view("<u2").astype(int)
    codes = raw[:, -4:].copy().view("<u4")[:, 0]
    levels = np.array([31, 63, 31])
    rgb = np.stack([ends >> 11, ends >> 5 & 63, ends & 31], 2)
    rgb = np.minimum(np.rint(rgb * tint), levels).astype(int)
    new = rgb[..., 0] << 11 | rgb[..., 1] << 5 | rgb[..., 2]
    # Which end is larger tells how a block's codes read: keep it so.
    if fmt == 12:
        four = ends[:, 0] > ends[:, 1]
        turned = np.where(four, new[:, 0] < new[:, 1], new[:, 0] > new[:, 1])
        new[turned] = new[turned][:, ::-1]
        low = np.uint32(0x55555555)
        codes = np.where(turned, codes ^ np.where(four, low, ~codes >> np.uint32(1) & low), codes)
        codes = np.where(four & (new[:, 0] == new[:, 1]), np.uint32(0), codes)
    raw[:, -8:-4] = new.astype("<u2").view(np.uint8)
    raw[:, -4:] = codes.astype("<u4")[:, None].view(np.uint8)
    return raw.tobytes()


def mip_levels(dds):
    """(format number, [(width, height, blocks)]) of a DXT1 or DXT5 image down to 4 texels, with any
    missing levels made. Empty for a smaller one: a placeholder."""
    form, width, height, blocks = read_dds(dds)
    if form not in ("DXT1", "DXT5"):
        raise ValueError(f"unsupported texture format {form}")
    fmt, at, out = (12 if form == "DXT1" else 15), 0, []
    while min(width, height) >= 4 and at + (size := texture_bytes(fmt, width, height)) <= len(blocks):
        out.append((width, height, blocks[at:at + size]))
        width, height, at = width // 2, height // 2, at + size
    if not out and min(width, height) >= 4:
        raise ValueError("cut short texture")
    while out and min(out[-1][:2]) >= 8:
        out.append(_halve_texture((fmt, *out[-1]))[1:])
    return fmt, out


def specular_map(dds, colors):
    """DOA5's specular map with its material's color as the strength and its power as the gloss, or None
    when it is black."""
    fmt, levels = mip_levels(dds)
    if not levels:
        return None
    while len(levels) > 1 and max(levels[0][:2]) > SPECULAR_SIZE:
        levels = levels[1:]
    strength = np.dot(colors[8:11], (0.3, 0.59, 0.11))
    gloss = round(255 * min(max((np.log2(max(colors[11], 1)) - 1) / 8, 0), 1))  # power 2^(1 + 8 gloss)
    out, peak = [], 0
    for _width, _height, blocks in levels:
        raw = np.frombuffer(blocks, np.uint8).reshape(-1, 8 if fmt == 12 else 16)[:, -8:]
        ends = raw[:, :4].copy().view("<u2")
        light = (ends >> 11) / 31 * 0.3 + (ends >> 5 & 63) / 63 * 0.59 + (ends & 31) / 31 * 0.11
        red = np.rint(np.minimum(light * strength, 1) * 31).astype(np.uint16)
        peak = max(peak, red.max())
        block = np.zeros((len(raw), 16), np.uint8)
        block[:, :2] = gloss
        block[:, 8:12] = (red << 11).astype("<u2").view(np.uint8)
        block[:, 12:] = raw[:, 4:]
        out.append(block.tobytes())
    return make_dds("DXT5", *levels[0][:2], out) if peak else None


def material_files(model):
    """{file name: DDS} of the normal and specular maps, named for the textures the XPR ended up with."""
    surface, looks = model.surface, {}
    for look in np.argsort(-np.bincount(surface.look, minlength=len(surface.looks)), kind="stable").tolist():
        kind = surface.looks[look]
        if kind.image in model.look_texture:
            looks.setdefault(model.look_texture[kind.image], kind)  # the one most faces draw
    out = {}
    for number, kind in looks.items():
        fmt, width, height, blocks = model.textures[(0, number)]
        source, key = surface.models[kind.model], texture_key(fmt, width, height, blocks)
        if kind.normal is not None:
            form, levels = mip_levels(source.texture(kind.normal))
            if levels:
                out[file_name(fmt, width, height, key, "n")] = make_dds(
                    "DXT1" if form == 12 else "DXT5", *levels[0][:2], [blocks for _w, _h, blocks in levels])
        if kind.specular is not None and (data := specular_map(source.texture(kind.specular), kind.colors)):
            out[file_name(fmt, width, height, key, "s")] = data
    return out


def shadow_faces(surface):
    """Every opaque triangle, on the bone it follows most, with corners merged on a coarse grid:
    the shadow is a flat outline, and the joints between rigid objects would leave gaps in it."""
    s = surface
    opaque = ~np.array([k.blend for k in s.looks])[s.look]
    faces = s.faces[opaque]
    bone = s.bones[faces].sum(1).argmax(1)
    out = {}
    for b in range(15):
        mine = faces[bone == b]
        if not len(mine):
            continue
        used, index = np.unique(mine, return_inverse=True)
        cell = np.round((s.local[used, :3]) / SHADOW_GRID).astype(np.int64)
        _, first, merged = np.unique(cell, axis=0, return_index=True, return_inverse=True)
        index = merged.ravel()[index].reshape(mine.shape)
        index = index[(index[:, 0] != index[:, 1]) & (index[:, 1] != index[:, 2]) & (index[:, 0] != index[:, 2])]
        index = np.unique(index, axis=0)
        if len(index):
            out[b] = (used[first], index)
    return out


def build_model(name, models, rig, dynamic=dynamic_nodes, head=None):
    surface = Surface(models, rig, dynamic)
    if head is not None:
        head.fit(surface)
    model = Model(name, rig, surface)
    eye = surface.eye[surface.faces]
    eyes = np.where((eye == eye[:, :1]).all(1), eye[:, 0], 0)
    for bone in (17, 21):
        if (eyes == bone).any():
            model.high[bone] = model.add_faces(bone, np.flatnonzero(eyes == bone))
    body = np.flatnonzero(eyes == 0)
    faces = surface.faces[body]
    cloth = (surface.loose[faces] >= CLOTH_WEIGHT).any(1)
    if trimmed := stiffen_trim(surface, faces[~cloth]):
        model.notes.append(f"{trimmed} loose pieces hang on one bone")
    owner, held = split_faces(surface, faces, cloth)
    turn = twist_forearms(surface, faces, owner)
    # Cloth: one object per model and bone. Without the .mcl it hangs rigidly on that bone.
    model.cloth = []
    attach = surface.bones[faces[cloth]].sum(1).argmax(1)
    of = surface.model[faces[cloth][:, 0]]
    for m, bone in sorted(set(zip(of.tolist(), attach.tolist()))):
        number = model.add_faces(bone, body[cloth][(of == m) & (attach == bone)])
        for level in (1, 9):  # drawn near and far
            model.extra[level].append((bone, number))
        used = model.source[number]
        model.cloth.append(Piece(number, bone, models[m], surface.local[used, :3], surface.local[used, 3:],
                                 surface.weight[used], surface.joint[used] - surface.first_node[m], m > 0,
                                 held[surface.group[used]]))
    for number in np.unique(owner[~cloth]).tolist():
        mine = body[owner == number]
        if number >= 300:  # draw bones 128 and 129 are the copies; the second list keeps to the plain 15
            lower = model.add_faces(number - 300, mine)
            model.extra[1].append(({4: 128, 10: 129}[number - 300], lower))
            model.extra[9].append((number - 300, lower))
        elif number >= 200:
            model.twist[number - 200] = model.add_faces(number - 200, mine, turn=turn)
            model.extra[9].append((number - 200, model.twist[number - 200]))
        elif number >= 100:
            model.joint[number - 100] = model.add_faces(number - 100, mine, held)
        else:
            model.high[number] = model.add_faces(number, mine)
    nothing = Material(np.array([0, 1, 2, -1]), None, (0.0,) * 13, False, True)
    for bone in range(15):
        if bone not in model.high:  # the draw lists need all 15
            model.high[bone] = model.add(bone, np.tile([0, 0, 0, 0, 1, 0, 0, 0], (3, 1)), [nothing])
    model.low = {b: model.high[b] for b in range(15)}
    flat = (0.0, 0.0, 0.0, 1, 1, 1, 1, 1, 0, 0, 0, 1, 0.0)
    for bone, (used, index) in shadow_faces(surface).items():
        vertices = np.hstack([surface.local[used, :3] - model.origins[bone], surface.local[used, 3:],
                              np.zeros((len(used), 2))])
        model.shadow[bone] = model.add(bone, vertices, [Material(strip_indices(index), None, flat, False, False)])
    model.shadow = {b: model.shadow.get(b, model.high[b]) for b in range(15)}
    return model


def pose_skins(model):
    """The objects DOA2U gives poses: {bone: Skin} for the chest, head and hands."""
    s, rig = model.surface, model.surface.rig
    names, parent, bind = [], [], []
    for first, tmc in zip(s.first_node, s.models):
        names += tmc.nodes
        parent += [p + first if p >= 0 else -1 for p in tmc.parent]
        frames = tmc.bind.copy()
        frames[:, 3, :3] += rig.shift(tmc)
        bind.append(frames)
    corners = {number: np.unique(s.group[used]) for number, used in model.source.items()}
    skins = {}
    for bone in (CHEST, HEAD, 5, 11):
        number = model.high[bone]
        used = model.source.get(number, np.zeros(0, int))  # empty for a hand the costume hides or replaces
        shared = np.concatenate([c for other, c in corners.items() if other != number])
        matrix = np.eye(4)
        if bone in (5, 11):
            matrix[:3, :3] = rig.turn[bone]
            matrix[3, :3] = -rig.origin5[bone] @ rig.turn[bone]
        else:  # the torso bends as it moves over, so this holds only near the bone
            matrix[3, :3] = (rig.lift if bone == HEAD else 0) - rig.origin5[HIPS] - rig.origin2[bone]
        triangles = s.faces[np.isin(s.faces, used).all(1)]
        skins[bone] = Skin(number, names, parent, np.concatenate(bind), s.bind[used, :3], s.bind[used, 3:], s.joint[used],
                           s.weight[used], matrix, np.isin(s.group[used], shared),
                           model.vertices[number][:, :6].astype(float), np.searchsorted(used, triangles))
    return skins


def add_poses(model, host, template, stock_xpr):
    """DOA2U's hand, face and chest shapes for this costume. The hands' own rest shape is DOA2U's."""
    model.morphs = morph_sets(pose_skins(model), host, template, stock_xpr)
    if len(model.morphs) > 4 and len(model.morphs[4][1]) > CHEST_VERTICES:
        number, moving, poses = model.morphs[4]
        model.morphs[4] = number, moving[:1], np.repeat(poses[:1, :1], len(poses), 0)
        model.notes.append("still chest")
    for number, moving, poses in model.morphs[:2]:
        rest = poses[0].copy()
        if number & 0x80000000:  # stored mirrored
            rest[:, ::3] *= -1
        model.vertices[number & 0x7FFFFFFF][moving, :rest.shape[1]] = rest


def convert_doa5_costume(name, models, host, template, offsets, stock_xpr, *, skeleton=None, joint_template=None,
                         stock_head=False):
    """Convert one costume's models (body, then face and hair) into verified (xpr, cat, mcl, notes, material maps).
    The mcl is empty when nothing hangs loose. With `stock_head`, the template's head replaces DOA5's."""
    require_numpy()
    if skeleton is None:
        eye = MEASURED_EYES[host]
    else:
        eye = struct.unpack_from("<3f", skeleton, 17 * 16)
    rig = Rig(models[0], next((m for m in models[1:] if m.node("OPT_Face_l_eye") is not None), None), offsets, eye,
              slim=stock_head and host in SLIM_HOSTS)
    head = None
    if stock_head:
        head, body = StockHead(host, template, stock_xpr), models[0]
        body.parts = [p for p in body.parts if not HEAD_PARTS.search(p.object.lower())]
        models = [body]
    model = build_model(name, models, rig, head=head)
    model.skeleton = skeleton
    add_poses(model, host, template, stock_xpr)
    if head:
        head.attach(model)
    fit_textures(model)
    cat = make_cat(model, template, joint_template=joint_template)
    xpr = make_xpr(model)
    verify_converted(model, template, xpr, cat)
    mcl = make_layers(model.cloth, rig, model.notes)
    return xpr, cat, mcl, [*model.reduced, *model.notes], material_files(model)
