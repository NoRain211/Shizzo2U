# SPDX-License-Identifier: GPL-3.0-or-later
"""Put a fighter's stock DOA2U head on a converted costume.

The head, eyes, neck joint, face shapes and hair physics are taken over from one
stock costume with new object numbers. The costume gives way at the neck: its
skin moves onto the stock neck, ends where that starts, and takes its color,
most exactly right at the seam.
Under what the costume wears on the head, the stock head moves in, so hats,
masks and collars stay on top of the hair and skin.
"""
from dataclasses import replace
import re
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa4 import draws, stock_effect_pack
from costume_doa5_data import read_dds
from costume_format import apv_sets, cat_section_end, parse_xpr, read_joints, require_numpy, u16, u32

CHEST, HEAD = 0, 1
EYES = (17, 21)
# The stock costume whose head to take. Costume 0 of these fighters has a scarf, collar or hat on it, and Christie's
# moves part of her jacket with the head. All of Ryu's have the hood.
SOURCE = {"kas": 4, "gen": 3, "leo": 2, "bas": 2, "bay": 6, "lei": 16, "cri": 17}
# The usual color of DOA5's skin textures, the median over all of a fighter's costumes. A costume with a tan or a
# monster's skin keeps its difference from it.
SKIN = {"aya": (216, 163, 140), "bas": (175, 124, 93), "bay": (170, 118, 84), "cri": (206, 162, 132),
        "ein": (181, 130, 93), "gen": (156, 118, 90), "hel": (206, 160, 137), "jan": (175, 124, 93),
        "kas": (203, 154, 132), "kor": (206, 154, 132), "lei": (206, 154, 132), "leo": (159, 113, 82),
        "ryu": (142, 106, 84), "tin": (206, 154, 132), "zac": (79, 50, 30)}
# What a DOA5 body model may bring of its own head. Wigs stay, as hats do.
HEAD_PARTS = re.compile(r"hair(?!_ribb?on|_band)|matuge|[lr]eye|eyes|face|_hear$")
NECK_WIDTH = 0.11    # model units (meters) from the neck's middle, for a neck piece no wider than this
NECK_FADE = 0.06     # over this much the skin below the neck goes back to its own place
COLOR_FADE = 0.09    # and over this much its texture goes back to its own shade
NECK_OVERLAP = 8e-4  # the costume's skin ends this far under the stock neck
LAYER = 0.006, 0.015  # what lies this close to the skin at the neck moves with it, and from the second on not at all
GEAR_ROOM = 0.002    # stays free under what is worn on the head
GEAR_REACH = 0.10    # the most that hair moves in under a hat
CLOSE_REACH = 0.02   # and that anything does under one of several layers


def _records(section):
    """(directory entry, record offset, bone or None, [(object number's offset, struct format)]) of the physics
    records that name an object: strands, grids, attachments, and vertices copied to the far model."""
    lead = None
    for entry in range(0, len(section), 8):
        kind = u32(section, entry)
        if kind == 0xFF:
            return
        at = u32(section, entry + 4)
        lead = lead if kind == 0xFE else kind
        if lead == 1:
            names = u32(section, at + 0x4C)
            if u16(section, names) >= 0xFFFE:  # its links move the vertices of one object
                fields = [(names + 2, "<H")]
            else:  # each link draws its own
                fields = [(names + 2 * k, "<H") for k in range(section[at])]
            if u32(section, at + 0x44):
                fields.append((at + 2, "<B"))
            if second := u32(section, at + 0x60):  # the same hair once more, see-through
                fields.append((u32(section, second) + 2, "<H"))
            yield entry, at, section[at + 1], fields
        elif lead == 2:
            yield entry, at, section[at + 2], [(at + 4, "<B")]
        elif lead == 3:
            yield entry, at, section[at + 3], [(at, "<H")]
        elif lead == 0xFA:
            yield entry, at, None, [(at + 2, "<H"), (at + 4, "<H")]
        elif lead == 0xFB:
            yield entry, at, None, [(at, "<H")]


def _triangles(xpr, obj):
    """(material, triangles) per draw of a stock object."""
    _count, _at, length, start = obj.slots[0]
    line = np.frombuffer(xpr, "<u2", length, start).astype(int)
    for material in obj.mats:
        _stride, first, total, _kind = material.tail
        strip = line[first:first + total + 2]
        faces = np.stack([strip[:-2], strip[1:-1], strip[2:]], 1)
        yield material, faces[(faces[:, 0] != faces[:, 1]) & (faces[:, 1] != faces[:, 2]) & (faces[:, 0] != faces[:, 2])]


def _parent_share(cat, p, count):
    """How much each vertex of a stock joint follows the parent bone, and where that list ends."""
    out = np.zeros(count)
    while u32(cat, p):
        share = u32(cat, p) / 16
        p += 4
        while u32(cat, p) != 0xFFFFFFFF:
            while u32(cat, p) != 0xFFFFFFFF:
                out[u32(cat, p) // 32] = share
                p += 4
            p += 4
        p += 4
    return out, p + 4


def _texels(fmt, width, height, blocks, uv):
    """RGBA of an image at some texture coordinates."""
    from PIL import Image
    if fmt == 6:
        image = np.frombuffer(blocks, np.uint8, 4 * width * height).reshape(height, width, 4)[:, :, [2, 1, 0, 3]]
    else:
        size = width * height // (2 if fmt == 12 else 1)
        image = np.asarray(Image.frombytes("RGBA", (width, height), bytes(blocks[:size]), "bcn", (1 if fmt == 12 else 3,)))
    at = np.floor(uv * (width, height)).astype(int) % (width, height)
    return image[at[:, 1], at[:, 0]].astype(float)


def _hue(colors):
    """How colors compare between their channels, whatever their brightness."""
    logs = np.log(np.maximum(colors, 1))
    return logs[..., :2] - logs[..., 1:]


def _middle(values, area):
    """The median of each column, weighted by area."""
    out = []
    for column in values.T:
        order = np.argsort(column)
        total = np.cumsum(area[order])
        out.append(column[order][np.searchsorted(total, total[-1] / 2)])
    return np.array(out)


def _near_mean(points, places, values, count):
    """The mean of `values` at the `count` places nearest each point."""
    gaps = np.linalg.norm(points[:, None] - places[None], axis=2)
    return values[np.argsort(gaps, axis=1)[:, :count]].mean(1)


def paint_blocks(width, height, uv, faces, values):
    """Per 4x4 block of an image, the value of the triangles laid over it (vertices x 3), and 1 elsewhere."""
    across, down = max(width // 4, 1), max(height // 4, 1)
    corners = uv[faces] * (across, down)
    steps = int(np.clip(np.ceil(np.ptp(corners, axis=1).max() * 2) if len(faces) else 1, 1, 64))
    total, count = np.zeros((down * across, 3)), np.zeros(down * across)
    for i in range(steps + 1):
        for j in range(steps + 1 - i):
            share = np.array([i, j, steps - i - j]) / steps
            at = np.floor((corners * share[:, None]).sum(1)).astype(int) % (across, down)
            block = at[:, 1] * across + at[:, 0]
            np.add.at(total, block, (values[faces] * share[:, None]).sum(1))
            np.add.at(count, block, 1)
    out = np.where(count[:, None] > 0, total / np.maximum(count, 1)[:, None], 0).reshape(down, across, 3)
    known = (count > 0).reshape(down, across)
    # Filtering reads past a triangle's edge: its neighbors take the same value.
    around = [(np.roll(out, s, (0, 1)), np.roll(known, s, (0, 1))) for s in ((0, 1), (0, -1), (1, 0), (-1, 0))]
    near = sum(k for _, k in around)
    grown = sum(v * k[..., None] for v, k in around) / np.maximum(near, 1)[..., None]
    out = np.where(known[..., None], out, np.where(near[..., None] > 0, grown, 1))
    return out.reshape(-1, 3)


def _areas(points, faces):
    a, b, c = (points[faces[:, k], :3] for k in range(3))
    return np.linalg.norm(np.cross(b - a, c - a), axis=1) / 2


def nearest_on(points, triangles, block=64):
    """The nearest place on a surface for each point: (triangle, its corners' shares, place, distance)."""
    a, ab, ac = triangles[:, 0], triangles[:, 1] - triangles[:, 0], triangles[:, 2] - triangles[:, 0]
    d00, d01, d11 = (ab * ab).sum(1), (ab * ac).sum(1), (ac * ac).sum(1)
    det = np.maximum(d00 * d11 - d01 * d01, 1e-20)
    out = [[], [], [], []]
    for start in range(0, len(points), block):
        p = points[start:start + block, None]
        ap = p - a
        d20, d21 = (ap * ab).sum(2), (ap * ac).sum(2)
        v, w = (d11 * d20 - d01 * d21) / det, (d00 * d21 - d01 * d20) / det
        inside = (v >= 0) & (w >= 0) & (v + w <= 1)
        # Outside, the nearest place is on one of the three sides.
        s = np.clip(d20 / np.maximum(d00, 1e-20), 0, 1)
        t = np.clip(d21 / np.maximum(d11, 1e-20), 0, 1)
        side = ac - ab
        r = np.clip(((ap - ab) * side).sum(2) / np.maximum((side * side).sum(1), 1e-20), 0, 1)
        shares = np.stack([np.stack(x, 2) for x in ((v, w), (s, 0 * s), (0 * t, t), (1 - r, r))], 2)
        gap = np.linalg.norm(ap[:, :, None] - shares[..., :1] * ab[:, None] - shares[..., 1:] * ac[:, None], axis=3)
        gap[:, :, 0] = np.where(inside, gap[:, :, 0], np.inf)
        row = np.arange(len(gap))
        tri, which = np.unravel_index(gap.reshape(len(gap), -1).argmin(1), gap.shape[1:])
        share = shares[row, tri, which]
        out[0].append(tri)
        out[1].append(np.column_stack([1 - share.sum(1), share]))
        out[2].append(a[tri] + share[:, :1] * ab[tri] + share[:, 1:] * ac[tri])
        out[3].append(gap[row, tri, which])
    return [np.concatenate(x) for x in out]


def cover(origins, points, shell, block=16):
    """How far along the way from its origin each point should go to lie under the shell's triangles: 1 where nothing
    covers it badly."""
    out = np.ones(len(points))
    # Neighbors go together, so that each group meets only the triangles around its own rays.
    way = points - origins
    turn = np.arctan2(way[:, 0], way[:, 2])
    order = np.lexsort((turn, np.round(way[:, 1] / np.maximum(np.linalg.norm(way, axis=1), 1e-9) * 6)))
    low, high = shell.min(1), shell.max(1)
    for start in range(0, len(points), block):
        rows = order[start:start + block]
        o, ray = origins[rows, None], way[rows, None]
        length = np.maximum(np.linalg.norm(ray[:, 0], axis=1), 1e-9)
        ends = np.concatenate([o[:, 0], o[:, 0] + ray[:, 0] / length[:, None]])
        mine = shell[(low <= ends.max(0)).all(1) & (high >= ends.min(0)).all(1)]
        if not len(mine):
            continue
        a, ab, ac = mine[:, 0], mine[:, 1] - mine[:, 0], mine[:, 2] - mine[:, 0]
        h = np.cross(ray, ac)
        det = (ab * h).sum(2)
        det = np.where(np.abs(det) < 1e-14, np.inf, det)
        s = o - a
        u = (s * h).sum(2) / det
        q = np.cross(s, ab)
        v = (ray * q).sum(2) / det
        t = (ac * q).sum(2) / det
        hit = (u >= 0) & (v >= 0) & (u + v <= 1) & (t > 0)
        room = GEAR_ROOM / length
        over = (hit & (t >= 1 + room[:, None])).any(1)
        under = np.where(hit & (t < 1 + room[:, None]), t, 0).max(1)
        reach = np.where(over, CLOSE_REACH, GEAR_REACH)
        move = (under > 0) & ((1 - under) * length < reach)
        out[rows] = np.where(move, np.clip(under - room, 0, 1), 1)
    return out


class StockHead:
    """The head of a stock costume, in memory shared by nobody: `fit` and `attach` change it."""

    def __init__(self, host, cat, xpr):
        require_numpy()
        self.host = host
        resources, _mdl, _size, objects = parse_xpr(xpr)
        lists = draws(cat)
        self.near = {bone: i for op, bone, i in lists[1] if op == 1 and bone in (HEAD, *EYES)}
        self.far = next(i for op, bone, i in lists[9] if op == 1 and bone == HEAD)
        joint = next((r for r in read_joints(cat) if r[4:] == (HEAD, CHEST)), None)
        base = u32(cat, 8)
        self.section = cat[base:cat_section_end(cat, base)]
        mine = {*self.near.values(), self.far}
        self.layers = []  # hair drawn once more, see-through
        for entry, at, bone, fields in _records(self.section):
            if bone == HEAD:
                mine |= {struct.unpack_from(form, self.section, at)[0] for at, form in fields}
                if u32(self.section, entry) == 3:
                    self.layers.append(u16(self.section, at))
        if joint:
            mine.add(joint[3])
        self.objects = sorted(mine)
        self.pack = stock_effect_pack(cat, xpr, self.objects)
        # Its vertices, the bone's joint at the origin.
        self.vertices = {i: np.frombuffer(e.slots[0][4], "<f4").reshape(-1, 8).copy()
                         for i, e in zip(self.objects, self.pack.objects)}
        self.shapes = [(vertices, np.stack(positions).copy())
                       for _mesh, _flip, vertices, positions, _n, _normals in apv_sets(cat)[2:4]]
        if len(self.shapes) < 2:
            raise ValueError("this stock costume has no face shapes")
        self.textures = [p for kind, p, _ in resources if kind == 4]
        self.xpr, self.cat, self.source = xpr, cat, objects
        self.joint = None
        if joint:
            _record, floats, words, number, *_ = joint
            self.joint = number
            self.share, end = _parent_share(cat, words, len(self.vertices[number]))
            self.ring = bytearray(cat[floats:words]), cat[words:end]

    def _skin(self, number):
        """The triangles of a stock object drawn as skin, and their texture's colors."""
        faces, colors = [np.zeros((0, 3), int)], [np.zeros((0, 3))]
        for material, mine in _triangles(self.xpr, self.source[number]):
            if material.w6c != self.skin.w6c or not material.ntex or material.tex[0][0] >= len(self.textures):
                continue
            at = self.textures[material.tex[0][0]]
            flags, start = u32(self.xpr, at + 12), u32(self.xpr, 8) + u32(self.xpr, at + 4)
            uv = self.vertices[number][mine][:, :, 6:8].mean(1)
            texels = _texels(flags >> 8 & 255, 1 << (flags >> 20 & 15), 1 << (flags >> 24 & 15), self.xpr[start:], uv)
            faces.append(mine)
            colors.append(texels[:, :3])
        faces, colors = np.concatenate(faces), np.concatenate(colors)
        if number == self.near[HEAD] and self.cheek is None:
            gaps = np.linalg.norm(self.vertices[number][faces][:, :, :3].mean(1) - self.beside_nose, axis=1)
            self.cheek = np.median(colors[np.argsort(gaps)[:20]], axis=0)
        # Christie's clothes have her skin's specular color too.
        like = np.abs(_hue(colors) - _hue(self.cheek)).max(1) < 0.2
        return faces[like], colors[like]

    def _find_skin(self, eye):
        """Its skin is what the cheek below an eye is drawn with: `skin`, whose specular color marks all of it."""
        number, self.beside_nose, self.cheek = self.near[HEAD], eye * (1.2, 1, 1) + (0, -0.03, 0), None
        points = self.vertices[number][:, :3]
        gaps = [(np.linalg.norm(points[faces].mean(1) - self.beside_nose, axis=1).min(), k, material)
                for k, (material, faces) in enumerate(_triangles(self.xpr, self.source[number])) if len(faces)]
        self.skin = min(gaps)[2]
        self._skin(number)

    def _bare_neck(self):
        """Take off what the stock neck wears: draws without skin become empty triangles."""
        skin = {*map(tuple, self._skin(self.joint)[0].tolist())}
        self.xpr = bytearray(self.xpr)
        start = self.source[self.joint].slots[0][3]
        for material, faces in _triangles(self.xpr, self.source[self.joint]):
            if sum(face in skin for face in map(tuple, faces.tolist())) < len(faces) / 2:
                _stride, first, total, _kind = material.tail
                at, count = start + 2 * first, total + 2
                self.xpr[at:at + 2 * count] = self.xpr[at:at + 2] * count
        self.pack = stock_effect_pack(self.cat, self.xpr, self.objects)

    def fit(self, surface):
        """Join the costume's surface and the head at the neck, and move the head in under what covers it."""
        rig = surface.rig
        at = rig.origin2[HEAD]
        self._find_skin(rig.eye)
        if self.joint is not None:
            self._bare_neck()
        skin = np.array([k.skin for k in surface.looks])[surface.look]
        self._match_color(surface, skin)
        if self.joint is not None:
            self._join_neck(surface, skin, at)
        skin = np.array([k.skin for k in surface.looks])[surface.look]
        self._cover(surface, skin, at)

    def _match_color(self, surface, skin):
        """Tint the costume's skin like the stock neck or face, and give it that one's material."""
        if not skin.any():
            return
        wants = []
        for number in (self.near[HEAD], self.joint):
            if number is not None:
                faces, colors = self._skin(number)
                wants.append(_middle(colors, _areas(self.vertices[number], faces)))
        # A neck much darker than the face has a shadow painted on it.
        want = wants[0] if wants[-1].sum() < 0.9 * wants[0].sum() else wants[-1]
        tint = tuple((want / SKIN[self.host]).tolist())
        # The converter draws 0.8 of a diffuse color. The stock shine is dull and even: no map of it.
        own = self.skin.colors
        colors = *(c / 0.8 for c in own[:3]), 1, *own[8:11], own[16]
        surface.looks = [replace(k, tint=tint, colors=(*k.colors[:4], *colors), specular=None) if k.skin else k
                         for k in surface.looks]

    def _join_neck(self, surface, skin, at):
        """End the costume's skin under the stock neck, and bend it along with that."""
        neck, head = self.vertices[self.joint], self.vertices[self.near[HEAD]]
        faces = np.concatenate([f for _, f in _triangles(self.xpr, self.source[self.joint])])
        above, _ = self._skin(self.near[HEAD])  # not the hair that hangs down to the shoulders
        stock = np.concatenate([neck, head])
        faces = np.concatenate([faces, above + len(neck)])
        share = np.concatenate([self.share, np.zeros(len(head))])
        used = np.unique(surface.faces[skin])
        place = surface.local[used, :3] - at
        torso = surface.bones[used][:, [CHEST, HEAD, 2]].sum(1) > 0.5
        width = max(NECK_WIDTH, 1.1 * np.hypot(neck[:, 0], neck[:, 2]).max())
        middle = max(-0.05, neck[:, 1].min() - 0.03)  # Bass's starts high
        used = used[torso & (np.hypot(place[:, 0], place[:, 2]) < width) & (np.abs(place[:, 1] - middle) < 0.12)]
        if not len(used):
            return
        place = surface.local[used, :3] - at
        tri, corner, on, gap = nearest_on(place, stock[faces][:, :, :3])
        normal = (stock[faces[tri]][:, :, 3:6] * corner[:, :, None]).sum(1)
        normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-9)
        off = place - on
        # Straight above or below the stock surface, not past its edge.
        side = np.linalg.norm(off - (off * normal).sum(1, keepdims=True) * normal, axis=1)
        under = (side < 0.002) & (gap < 0.03)
        if under.sum() < 12:  # they barely overlap: its edge will do
            under = (side < 0.6 * gap) & (gap < 0.04)
        if not under.any():
            return
        gaps = np.linalg.norm(place[:, None] - place[None, under], axis=2)
        near = gaps.argmin(1)
        fade = np.clip(1 - gaps.min(1) / NECK_FADE, 0, 1)
        fade = (fade * fade * (3 - 2 * fade))[:, None]
        move = (on - NECK_OVERLAP * normal - place)[under][near]
        cloth = np.setdiff1d(np.unique(surface.faces[~skin]), used)
        cloth = cloth[(surface.loose[cloth] < 0.02) & (np.linalg.norm(surface.local[cloth, :3] - at, axis=1) < 0.25)]
        apart = np.linalg.norm(surface.local[cloth, None, :3] - at - place[None], axis=2)
        beside, apart = apart.argmin(1), apart.min(1)
        cloth, beside, apart = (values[apart < LAYER[1]] for values in (cloth, beside, apart))
        along = np.clip((LAYER[1] - apart) / (LAYER[1] - LAYER[0]), 0, 1)[:, None] * fade[beside]
        surface.local[cloth, :3] += along * (move + 2 * NECK_OVERLAP * normal[under][near])[beside]
        surface.local[used, :3] += fade * move
        turned = (1 - fade) * surface.local[used, 3:] + fade * np.where(under[:, None], normal, surface.local[used, 3:])
        surface.local[used, 3:] = turned / np.maximum(np.linalg.norm(turned, axis=1, keepdims=True), 1e-9)
        self._match_seam(surface, skin, used, place, under, near, gaps.min(1))
        parent = (share[faces[tri]] * corner).sum(1)[under][near]
        bones = np.zeros((len(used), 15))
        bones[:, HEAD], bones[:, CHEST] = 1 - parent, parent
        surface.bones[used] = (1 - fade) * surface.bones[used] + fade * bones
        surface.bones[cloth] = (1 - along) * surface.bones[cloth] + along * bones[beside]
        hidden = np.zeros(len(surface.local), bool)
        hidden[used[under | (place[:, 1] > (neck[:, 1].min() + neck[:, 1].max()) / 2)]] = True
        keep = ~(skin & hidden[surface.faces].all(1))
        surface.faces, surface.look, surface.order = surface.faces[keep], surface.look[keep], surface.order[keep]

    def _match_seam(self, surface, skin, used, place, under, near, gap):
        """Shade the skin's texture toward the stock neck's own color at the nearest place where they meet."""
        looks, faces = surface.look[skin], surface.faces[skin]
        colors = np.zeros((len(surface.local), 3))
        images = {}
        for number in np.unique(looks):
            kind = surface.looks[number]
            image = images.setdefault((kind.model, kind.texture), [surface.models[kind.model].texture(kind.texture), []])
            image[1].append(faces[looks == number])
        for key, (data, mine) in images.items():
            form, width, height, blocks = read_dds(data)
            images[key] = width, height, mine = width, height, np.concatenate(mine)
            points = np.intersect1d(mine, used)
            tint = next(k.tint for k in surface.looks if k.skin and (k.model, k.texture) == key)
            colors[points] = tint * _texels(12 if form == "DXT1" else 15, width, height, blocks, surface.uv[points])[:, :3]
        stock, seen = [], []
        for number in (self.joint, self.near[HEAD]):
            triangles, color = self._skin(number)
            stock.append(self.vertices[number][triangles][:, :, :3].mean(1))
            seen.append(color)
        meet = place[under]
        want = _near_mean(meet, np.concatenate(stock), np.concatenate(seen), 6)
        have = _near_mean(meet, place, colors[used], 8)
        ratio = np.clip(want / np.maximum(have, 1), 0.6, 1.6)
        ratio = _near_mean(meet, meet, ratio, 6)
        fade = np.clip(1 - gap / COLOR_FADE, 0, 1)
        fade = (fade * fade * (3 - 2 * fade))[:, None]
        shade = np.ones((len(surface.local), 3))
        shade[used] = 1 + fade * (ratio[near] - 1)
        self.seam = have, want  # for checks
        for key, (width, height, mine) in images.items():
            if (shade[mine] != 1).any():  # with the unshaded triangles, whose blocks must stay as they are
                surface.paint[key] = paint_blocks(width, height, surface.uv, mine, shade)

    def _cover(self, surface, skin, at):
        fixed = (surface.loose[surface.faces] < 0.02).all(1)
        points = surface.local[:, :3] - at
        close = np.linalg.norm(points[surface.faces].mean(1), axis=1) < 0.35
        shell = points[surface.faces[~skin & fixed & close]]
        if not len(shell):
            return
        eye = surface.rig.eye
        middle, low = np.array([0, eye[1] + 0.02, eye[2] - 0.075]), np.array([0, -0.10, -0.02])
        # All layers move as one, or hair comes apart from its see-through copy.
        numbers = [n for n in dict.fromkeys((self.near[HEAD], self.far, self.joint, *self.layers)) if n is not None]
        starts = np.cumsum([0] + [len(self.vertices[n]) for n in numbers])
        places, same = np.unique(np.concatenate([self.vertices[n][:, :3] for n in numbers]), axis=0, return_inverse=True)
        places, same = places.astype(float), same.ravel()
        # Hair that hangs past the neck stays outside the collar.
        ours = places[:, 1] > 0.02
        faces = []
        for number, start in zip(numbers, starts):
            ours[same[start + self._skin(number)[0]]] = True
            faces += [same[start + f] for _, f in _triangles(self.xpr, self.source[number])]
        faces = np.unique(np.sort(np.concatenate(faces), axis=1), axis=0)
        sides = np.linalg.norm(places[faces] - places[np.roll(faces, 1, axis=1)], axis=2).max(1)
        # The corners alone are not enough: a flat side can come through between them.
        faces = faces[ours[faces].all(1) & (sides > 0.008)]
        owners = np.concatenate([np.flatnonzero(ours)[:, None].repeat(3, 1), faces, faces[:, [0, 1, 1]],
                                 faces[:, [1, 2, 2]], faces[:, [2, 0, 0]]])
        place = places[owners].mean(1)
        t = np.clip((place[:, 1] - low[1]) / (middle[1] - low[1]), 0, 1)
        origins = low + t[:, None] * (middle - low)
        origins[:, 1] = np.clip(place[:, 1], low[1], middle[1])
        pull = (origins - place) * (1 - cover(origins, place, shell))[:, None]
        order = np.argsort(np.linalg.norm(pull, axis=1))
        moves = np.zeros(places.shape)
        moves[owners[order]] = pull[order, None]  # the largest last, so it stays
        for number, start in zip(numbers, starts):
            move = moves[same[start:start + len(self.vertices[number])]]
            self.vertices[number][:, :3] += move
            if number == self.near[HEAD]:
                for vertices, shapes in self.shapes:
                    shapes += move[vertices].astype("f4")
            if number == self.joint:
                self._move_ring(move)

    def _move_ring(self, move):
        """The joint keeps its own copy of the positions, one row for vertices at one place."""
        floats, words = self.ring
        p, row = 0, 10
        while u32(words, p):
            p += 4
            while u32(words, p) != 0xFFFFFFFF:
                old = struct.unpack_from("<3f", floats, 16 * row)
                struct.pack_into("<3f", floats, 16 * row, *(old + move[u32(words, p) // 32]))
                while u32(words, p) != 0xFFFFFFFF:
                    p += 4
                p += 4
                row += 2
            p += 4

    def attach(self, model):
        """Give the converted model this head in place of its own."""
        base = len(model.mesh)
        number = {i: base + k for k, i in enumerate(self.objects)}
        model.effect_pack = replace(self.pack, objects=tuple(
            replace(e, slots=((*e.slots[0][:4], self.vertices[i].astype("<f4").tobytes()), *e.slots[1:]))
            for i, e in zip(self.objects, self.pack.objects)))
        for k, (vertices, shapes) in enumerate(self.shapes, 2):
            model.morphs[k] = (number[self.near[HEAD]], vertices, shapes)
        own = model.high[HEAD]
        if own in model.source:  # what the costume wears on the head
            model.extra[1].append((HEAD, own))
            model.extra[9].append((HEAD, own))
        model.high[HEAD], model.low[HEAD] = number[self.near[HEAD]], number[self.far]
        model.shadow[HEAD] = number[self.far]
        for bone in EYES:
            if bone in self.near:
                model.high[bone] = number[self.near[bone]]
        model.stock_joints = () if self.joint is None else ((number[self.joint], *map(bytes, self.ring)),)
        model.stock_physics = self._physics(number)

    def _physics(self, number):
        """The stock physics with only the head's records listed. The others stay behind unused, so offsets hold."""
        out, kept = bytearray(self.section), []
        for entry, at, bone, fields in _records(self.section):
            names = [struct.unpack_from(form, self.section, field)[0] for field, form in fields]
            if bone in (None, HEAD) and all(name in number for name in names):
                kept.append((u32(self.section, entry), at))
                for (field, form), name in zip(fields, names):
                    struct.pack_into(form, out, field, number[name])
        for k, entry in enumerate(kept):
            struct.pack_into("<2I", out, 8 * k, *entry)
        struct.pack_into("<I", out, 8 * len(kept), 0xFF)
        return bytes(out)
