# SPDX-License-Identifier: GPL-3.0-or-later
"""Turn Dead or Alive 1 Ultimate hair, sash and skirt chains into DOA2U physics.

DOA1U swings one rigid object per chain link and moves skirts vertex by vertex.
Both become DOA2U kind-1 chains: a rigid object per link, or one skinned chain
per skirt strand. Vectors are in the space of the bone a chain hangs from.
"""
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_doa1_joints import between, strip_of, triangles
from costume_doa3_physics import CAP_UV, parse_physics_dir
from costume_doa4_rig import PARENT
from costume_format import cat_section_end, f32s, u32

TURN = 0x10000            # DOA1U's full circle
CHAIN_BYTES = 0x64
NEARLY_FIXED = TURN // 8   # a PlayStation link that may turn less than this
CARRY = 0.5               # share of last frame's movement a link keeps, from stock rigid chains
STRAND_CARRY = 0.3        # the same, from stock Kasumi's skirt strands
STRAND_GRAVITY = 0.02
STRAND_WIND = 0.4
# DOA2U chains have no angle limits, so a strand holds its shape by force. Stock strands use 0.02.
# More than this drags the hem back into a raised thigh.
STRAND_HOLD = 0.04
LONGEST_STEP = 0.05
HIP_REACH = 0.05          # stock skirts' thigh colliders end 25 to 82 mm above the hip joint
THIGHS = 6, 12
LEG_DEPTH = 0.08          # more than 0.1 lifts the hem off a bent leg
SKINNED = 0xFFFE          # id list marker: vertices of one object, not an object per link


def portable(values):
    """Round off the last bits, which differ between CPUs after sin, cos or a matrix product.

    Netplay pairs only players whose costume files are identical.
    """
    return np.round(np.asarray(values, float), 9) + 0.0


def _rot_x(angle):
    c, s = np.cos(angle), np.sin(angle)
    return np.array([[1, 0, 0], [0, c, -s], [0, s, c]])


def _rot_z(angle):
    c, s = np.cos(angle), np.sin(angle)
    return np.array([[c, -s, 0], [s, c, 0], [0, 0, 1]])


def link_frame(direction):
    """DOA2U's rotation of a rigid link: turns -Y onto `direction` (DOA2.xbe 0x50100, mode 1)."""
    x, y, z = direction
    return _rot_x(np.arctan2(z, y) + np.pi) @ _rot_z(np.arctan2(x, np.hypot(y, z)))


def _allowed(angle, low, high):
    """The allowed angle nearest to `angle`; both limits -1 mean any angle."""
    if low == -1 == high:
        return angle
    turns = [angle + t for t in (0, TURN, -TURN)]
    return min((min(max(a, low), high) for a in turns), key=lambda c: min(abs(c - a) for a in turns))


def _sprung_angle(aim, start, force, spring, low, high):
    """Where a PlayStation link comes to rest between its pull towards `aim` and its spring back to `start`."""
    angle, speed = start, 0.0
    for _ in range(600):
        speed = 0.75 * (speed + force * np.sin(aim - angle) + spring * (start - angle))
        angle = min(max(angle + speed, low), high)
    return angle


def _sprung_pose(chain, pull, aim):
    """rest_pose for the PlayStation game, which turns every link from the bone by X, then Z."""
    unit = TURN / (2 * np.pi)
    turn_x, turn_z, spring = chain.spring
    turn_x, turn_z = turn_x / unit, turn_z / unit
    y, z = abs(pull[1]), abs(pull[2])
    # The game adds 32 * force in mm / stiffness to a speed counted in 1/4096 turns.
    scale = 32000 * 2 * np.pi / 4096 / chain.stiffness
    joint, rotation, out = np.zeros(3), np.eye(3), []
    for i, link in enumerate(chain.links):
        if i:
            joint = joint + rotation @ link.pos
        limits = np.array(link.limits) / unit
        # Each link springs back to the angles of the link before it.
        turn_x = _sprung_angle(aim[0], turn_x, scale * (y + z), spring, *limits[:2])
        turn_z = _sprung_angle(aim[1], turn_z, scale * (abs(pull[0]) + y + z), spring, *limits[2:])
        rotation = _rot_x(turn_x) @ _rot_z(turn_z)
        out.append((rotation, joint))
    return out


def rest_pose(chain):
    """[(rotation, joint relative to the root)] per link while a DOA1 fighter stands still."""
    pull = -np.array([0.0, chain.gravity, 0.0]) - chain.bias
    x = np.arctan2(-pull[2], -pull[1]) if pull[1] and pull[2] else 0.0
    z = np.arctan2(pull[0], np.hypot(pull[1], pull[2])) if pull[0] else 0.0
    if chain.spring is not None:
        return _sprung_pose(chain, pull, (x, z))
    unit = TURN / (2 * np.pi)
    joint, rotation, before, out = np.zeros(3), np.eye(3), (0.0, 0.0), []
    for i, link in enumerate(chain.links):
        # Angles are absolute; every link aims for the same pose within its own limits.
        now = (_allowed(x * unit, *link.limits[:2]) / unit, _allowed(z * unit, *link.limits[2:]) / unit)
        if i:
            joint = joint + rotation @ link.pos
        rotation = rotation @ _rot_z(now[1] - before[1]) @ _rot_x(now[0] - before[0])
        before = now
        out.append((rotation, joint))
    return out


def _record(links, bone, length, root, axis, gravity, stiffness, carry, wind, anchor=0, vertex=0,
            longest=LONGEST_STEP):
    """Kind-1 chain record; the caller fills the id, position and index offsets at +0x4C."""
    values = portable([length, gravity, stiffness, carry, *root, 0, *axis, 0, 1, 0, wind, longest])
    return struct.pack("<4B16f8I", links, bone, anchor, 1, *values, 32 * vertex, 0, 0, 0, 0, 0, 0, 0)


def _rigid_chain(chain, links, pose, root, frame, positions, chest, placed):
    count = len(links)
    ends = [joint for _rotation, joint in pose]
    if count > 1:
        chord = ends[-1]
    else:
        chord = pose[0][0] @ (0.0, -max(-positions(links[0].obj)[:, 1].min(), 0.02), 0.0)
    length = np.linalg.norm(chord) / max(count - 1, 1)
    direction = chord / np.linalg.norm(chord)
    up = np.array([0.0, chain.gravity, 0.0])
    force = np.linalg.norm(up + chain.bias)
    # DOA1U's spring answers in about sqrt(stiffness) frames, DOA2U's in length / (K * force).
    stiffness = float(np.clip(length / (np.sqrt(chain.stiffness) * force), 0.3, 1.2))
    longest = LONGEST_STEP
    if chain.spring is not None and np.ptp(links[-1].limits[:2]) < NEARLY_FIXED:
        # DOA2U has no angle limits, so force keeps a wing from swinging through the body.
        stiffness, longest = 0.3, 4 * length
        force = 2 * length / stiffness
    axis = frame @ (stiffness * (force * direction + up))
    direction = frame @ direction
    unturn = link_frame(direction).T
    for i, (link, (rotation, joint)) in enumerate(zip(links, pose)):
        # Links bend or differ in length; DOA2U's are equal and straight at rest.
        placed[link.obj] = (portable(unturn @ frame @ rotation),
                            portable(unturn @ (frame @ joint - i * length * direction)))
    record = _record(count, chain.bone, length, frame @ root, axis, 2 * (1 - CARRY) * stiffness * chain.gravity,
                     stiffness, CARRY, 0.4 if count == 1 else 1.0,
                     anchor=0 if chain.vertex is None else chest, vertex=chain.vertex or 0, longest=longest)
    return record, struct.pack(f"<{count}H", *(link.obj for link in links)), b"", b""


def _copies(points, vertex):
    """The vertices at one place: copies differ in UV or normal."""
    return np.flatnonzero(np.abs(points - points[vertex]).max(1) < 5e-4)


def split_skirt(mesh, strands):
    """Hang a strand halfway between each two neighbours, so that a skirt bends around a thigh.

    DOA1's flat panels are as wide as a leg and cut across it. `strands` is [(root, [vertices per
    link])], where a link's first vertex is its end. Returns the longer list and adds its vertices
    to `mesh`.
    """
    points = mesh.verts[:, :3].astype(float)
    strand, link, ends = np.full(len(points), -1), np.zeros(len(points), int), np.zeros(len(points), bool)
    for k, (_root, rows) in enumerate(strands):
        for i, row in enumerate(rows):
            for vertex in row:
                same = _copies(points, vertex)
                strand[same], link[same] = k, i + 1
                ends[same] |= vertex == row[0]  # a row can hold several copies of its end
    for vertex in np.flatnonzero(strand < 0):  # the waistband
        strand[vertex] = np.argmin([np.linalg.norm(points[vertex] - root) for root, _rows in strands])

    corners = [triangles(strip).tolist() for _record, strip in mesh.strips]
    middle = {}  # pair of strands -> {link: [edges]}
    for a, b, c in (corner for part in corners for corner in part):
        for i, j in ((a, b), (b, c), (c, a)):
            if strand[i] != strand[j] and max(link[i], link[j]) > 0:
                edges = middle.setdefault(tuple(sorted((strand[i], strand[j]))), {})
                edges.setdefault(max(link[i], link[j]), set()).add((min(i, j), max(i, j)))

    verts, halves = list(mesh.verts.astype(float)), {}
    out = list(strands)
    for (one, other), links in sorted(middle.items()):
        rows = []
        for i in range(1, len(strands[one][1]) + 1):
            # An edge between two ends comes first: its middle is the new link's end.
            level = {e for e in links.get(i, ()) if ends[e[0]] and ends[e[1]] and link[e[0]] == link[e[1]]}
            edges = sorted(level) + sorted(links.get(i, set()) - level)
            if not level:
                break  # these strands only meet at the waist
            rows.append(edges)
        if len(rows) < len(strands[one][1]) or len(rows) != len(strands[other][1]):
            continue
        for edges in rows:
            for edge in edges:
                halves[edge] = len(verts)
                verts.append(between(verts, *edge, 0.5))
        out.append(((strands[one][0] + strands[other][0]) / 2, [[halves[edge] for edge in edges] for edges in rows]))

    def split(corner):
        a, b, c = corner
        for a, b, c in ((a, b, c), (b, c, a), (c, a, b)):
            ab, bc, ca = (halves.get((min(e), max(e))) for e in ((a, b), (b, c), (c, a)))
            if ab is not None and ca is None:
                return [(a, ab, c), (ab, b, c)] if bc is None else [(ab, b, bc), (a, ab, bc), (a, bc, c)]
        return [corner] if ab is None else [(a, ab, ca), (ab, b, bc), (ca, bc, c), (ab, bc, ca)]

    mesh.strips = [(record, strip_of([t for corner in part for t in split(corner)]))
                   for (record, _strip), part in zip(mesh.strips, corners)]
    mesh.verts = np.array(verts, "<f4")
    return out


def _skirt_chain(bone, obj, root, rows, mesh):
    count = len(rows)
    step = (mesh[rows[-1][0]] - root) / count
    length = np.linalg.norm(step)
    # Every link basis has its origin at the link's end.
    y = -step / length
    z = np.array([0.0, -y[2], y[1]])
    z /= np.linalg.norm(z)
    basis = np.array([np.cross(y, z), y, z])
    positions, indices = b"", []
    for i, row in enumerate(rows):
        done = set()
        for vertex in row:
            if vertex in done:
                continue
            same = _copies(mesh, vertex)
            done.update(same)
            positions += struct.pack("<4f", *portable(basis @ (mesh[vertex] - (root + (i + 1) * step))), 0)
            indices += [int(v) * 32 | 1 for v in same[:-1]] + [int(same[-1]) * 32]  # bit 0: same point continues
        positions += struct.pack("<4f", 999, 0, 0, 0)  # ends the link
    lift = STRAND_GRAVITY / (2 * (1 - STRAND_CARRY))
    axis = STRAND_HOLD * step / length + (0.0, lift, 0.0)
    record = _record(count, bone, length, root, axis, STRAND_GRAVITY, 1.0, STRAND_CARRY, STRAND_WIND)
    return record, struct.pack("<2H", SKINNED, obj), positions, struct.pack(f"<{len(indices)}I", *indices)


def physics_section(costume, positions, frames):
    """Build DOA2U section B for `costume`.

    `positions(obj)` returns an object's DOA1U vertex positions; `frames` turns each bone's
    DOA1U axes into DOA2U's. Returns (section, {obj: (3x3, shift)}). The placed objects are
    drawn by the chains: bake `3x3 @ v + shift` into them and keep them out of the draw lists.
    """
    chest = costume.bones[0].obj
    parts, placed = [], {}
    for chain in costume.chains:
        root = chain.links[0].pos if chain.vertex is None else positions(chest)[chain.vertex]
        pose = rest_pose(chain)
        groups = [(chain.links, pose)]
        if len(pose) > 1 and np.linalg.norm(pose[-1][1]) < 1e-3:
            groups = [([link], [p]) for link, p in zip(chain.links, pose)]  # layers sharing one joint
        for links, group_pose in groups:
            parts.append(_rigid_chain(chain, links, group_pose, root, frames[chain.bone], positions, chest, placed))
    if costume.skirt is not None:
        bone, obj, strands = costume.skirt
        if not np.allclose(frames[bone], np.eye(3)):
            raise ValueError("a skirt hangs from a turned bone")
        parts += [_skirt_chain(bone, obj, root, rows, positions(obj)) for root, rows in strands]

    first = 8 * len(parts) + 8
    out = bytearray(first + CHAIN_BYTES * len(parts))
    struct.pack_into("<2I", out, first - 8, 0xFF, 0)
    for i, (record, *blobs) in enumerate(parts):
        at = first + CHAIN_BYTES * i
        struct.pack_into("<2I", out, 8 * i, 1, at)
        out[at:at + CHAIN_BYTES] = record
        for k, blob in enumerate(blobs):
            if blob:
                out += bytes(-len(out) % 4)
                struct.pack_into("<I", out, at + 0x4C + 4 * k, len(out))
                out += blob
    return bytes(out + bytes(-len(out) % 4)), placed


def section_b(cat):
    start = u32(cat, 8)
    return bytes(cat[start:cat_section_end(cat, start)])


def replace_section_b(cat, section):
    start = u32(cat, 8)
    end = cat_section_end(cat, start)
    out = bytearray(cat[:start] + section + cat[end:])
    for header in range(4, 0x14, 4):
        if u32(cat, header) > start:
            struct.pack_into("<I", out, header, u32(cat, header) + len(section) - (end - start))
    return bytes(out)


def chain_offsets(section):
    return [off for _k, kind, off in parse_physics_dir(section)[0] if kind == 1]


def settle(section, at, frames=600):
    """Link vectors of the chain at `at` once DOA2U's solver (0x591a0) comes to rest.

    Leaves out wind, floor and colliders.
    """
    count = section[at]
    length, gravity, stiffness, carry = f32s(section, at + 4, 4)
    axis = np.array(f32s(section, at + 0x24, 3))
    longest = f32s(section, at + 0x40, 1)[0]
    links = np.tile([0.0, -length, 0.0], (count, 1))
    speed, last = np.zeros((count, 3)), np.zeros((count, 3))
    joints = np.cumsum(links, axis=0) - links
    for _ in range(frames):
        joint = np.zeros(3)
        for i in range(count):
            lag = joints[i] - joint
            speed[i] = (speed[i] + lag - last[i]) * carry - (0.0, gravity / 2, 0.0)
            last[i] = lag
            step = stiffness * lag + speed[i] + axis
            step *= min(1.0, longest / max(np.linalg.norm(step), 1e-9))
            links[i] = (links[i] + step) * length / np.linalg.norm(links[i] + step)
            joints[i] = joint
            joint = joint + links[i]
    return links


def _fit_collider(record, points):
    """Shrink a borrowed collider that would push the rest pose; None when half of it would go."""
    shape, values = record[1], list(struct.unpack_from("<6f", record, 4))
    if shape in (2, 3, 6):
        if shape == 3:
            gap = np.linalg.norm(points - values[:3], axis=1)
        else:
            axis = int(values[0])
            u, v = CAP_UV[axis]
            points = points[(points[:, axis] > values[4]) & (points[:, axis] < values[5])]
            gap = np.hypot(points[:, u] - values[1], points[:, v] - values[2])
        radius = min([values[3], *(gap * 0.98)])
        if radius < values[3] / 2:
            return None
        values[3] = radius
        return record[:4] + struct.pack("<6f", *values)
    if shape in (0, 1, 5):
        hit = np.all((points > values[::2]) & (points < values[1::2]), axis=1)
    elif shape == 4:
        hit = (((points - values[:3]) / np.maximum(values[3:], 1e-6)) ** 2).sum(1) < 1
    else:
        hit = ((np.hypot(points[:, 0] - values[0], points[:, 1] - values[1]) < max(values[2:4]))
               & (points[:, 2] > values[4]) & (points[:, 2] < values[5]))
    return None if hit.any() else record


def leg_capsules(meshes):
    """[(bone, centre x, centre z, radius, lowest y, highest y)] around {leg bone: vertex positions}."""
    out = []
    for bone, points in meshes.items():
        low, high = points[:, 1].min(), min(points[:, 1].max(), 0.0)
        upper = points[points[:, 1] > (low + high) / 2][:, [0, 2]]  # where a skirt meets the leg
        middle, half = (upper.min(0) + upper.max(0)) / 2, np.ptp(upper, axis=0) / 2
        if bone in THIGHS:
            high = HIP_REACH  # a raised thigh swings a short hem past the end of its mesh
        out.append((bone, *portable(middle), float(portable(half.mean())), float(low), float(high)))
    return out


def _leg_collider(capsule, points):
    """Collider record of a leg for a strand whose links end at `points` when at rest.

    It is wider than the leg by as much as the strand leaves room for, because the panels between
    strands are flat. Its middle lies LEG_DEPTH further from the strand than the leg's own: once a
    raised thigh's middle passes a strand, the game would push that strand out behind the leg.
    """
    bone, x, z, radius, low, high = capsule
    away = np.array([x, z]) - points[-1, [0, 2]]
    x, z = portable([x, z] + LEG_DEPTH * away / (np.sqrt((away ** 2).sum()) or 1))
    gap = np.linalg.norm(points - np.column_stack(
        (np.full(len(points), x), np.clip(points[:, 1], low, high), np.full(len(points), z))), axis=1).min()
    radius = float(portable(np.clip(gap * 0.98, LEG_DEPTH + radius * 1.15, LEG_DEPTH + radius * 1.4)))
    return struct.pack("<4B6f", bone, 2, 0, 0, 1.0, x, z, radius, low, high)


def borrow_colliders(cat, host_cats, offsets, legs=()):
    """Give each chain the body colliders of the host's nearest stock chain on the same bone.

    DOA1U chains have none. Skirts also get `legs` from leg_capsules, which few stock chains
    collide with. Run after the skeleton stretch: stock colliders already fit the host.
    """
    origins = {2: np.zeros(3)}

    def origin(bone):
        if bone not in origins:
            origins[bone] = origin(PARENT[bone]) + offsets[bone]
        return origins[bone]

    donors = []
    for host_cat in host_cats:
        section = section_b(host_cat)
        for at in chain_offsets(section):
            if at + 0x4C <= len(section) and u32(section, at + 0x48):
                root = np.array(f32s(section, at + 0x14, 3))
                donors.append((section[at + 1], root, section, u32(section, at + 0x48)))

    out, lists = bytearray(section_b(cat)), {}
    for at in chain_offsets(bytes(out)):
        bone, root = out[at + 1], np.array(f32s(out, at + 0x14, 3))
        near = min((d for d in donors if d[0] == bone), key=lambda d: np.linalg.norm(d[1] - root), default=None)
        skirt = struct.unpack_from("<H", out, u32(out, at + 0x4C))[0] == SKINNED
        if near is None and not skirt:
            continue
        ends = root + np.cumsum(settle(bytes(out), at), axis=0)
        body = b"".join(_leg_collider(leg, ends + origin(bone) - origin(leg[0])) for leg in legs if skirt)
        section, p = near[2:] if near else (b"\x00\xff", 0)
        while section[p + 1] != 0xFF:
            record = bytes(section[p:p + 28])
            p += 28
            if skirt and record[0] not in (0, 1, 2):
                continue  # `legs` has this costume's own
            # shortcut: only torso and leg bones share axes at rest; copy arm colliders unfitted
            if record[0] in (0, 1, 2, 6, 7, 12, 13) and bone in (0, 1, 2):
                record = _fit_collider(record, ends + origin(bone) - origin(record[0]))
            body += record or b""
        if not body:
            continue
        body += b"\x00\xff" + bytes(26)
        if body not in lists:
            lists[body] = len(out)
            out += body
        struct.pack_into("<I", out, at + 0x48, lists[body])
    return replace_section_b(cat, bytes(out))
