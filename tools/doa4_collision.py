#!/usr/bin/env python3
"""Turn DOA4's own stage collision (S*_DAT.BIN) into the custom stage runtime's collision.bin (docs/stages.md, 1.3 B)."""

from __future__ import annotations

import math
import struct
from typing import Dict, Iterator, List, NamedTuple, Optional, Sequence, Tuple

CELL = 0.25
POLES = 0x100  # past DOA4's own wall ids
OUTSIDE = 0xF
DROP_EDGE = 0x16
DANGER = 0x14
STALL_FRONT = 0x23
# DOA4 wall type -> DOA2U wall type. 0x21 (a ledge) and 0x26 (a railing to fall over) are DOA2U's drop edge, as in the
# White Storm; its own 0x26 is a danger wall. 0x27, the Casino's neon sign, hurts as its 0x14 does.
WALL_TYPES = {0x10: 0x10, 0x1C: 0x10, 0x12: 0x12, 0x17: 0x12, 0x1A: 0x12, 0x1F: 0x12, 0x22: 0x12, STALL_FRONT: 0x12,
              0x24: 0x12, 0x21: 0x21, 0x26: DROP_EDGE, 0x27: DANGER}
# DOA4's wall groups: a set bit is an open one. 1 and 11 are open when the fight starts; a broken stall opens its own.
AT_START, ALL_OPEN = 0x401, 0xFFF

BANK = 2.0  # what is seen higher than this over a slope is not its ground

Point = Tuple[float, float]
Triangle = Sequence[Tuple[float, float, float]]


class Level(NamedTuple):
    """One floor of a stage: a chunk of S*_DAT.BIN, with the counts that DOA4's code passes beside it."""
    chunk: int
    vertices: int
    triangles: int
    walls: int
    box: Tuple[int, int, int, int]  # min x, max x, min z, max z
    height_scale: float
    starts: Tuple[Point, ...] = ()  # only what a fighter reaches from here; none: all of the floor
    max_x: float = math.inf         # walls past it are out of reach
    allow_fall: bool = False        # a fall only passes through
    bounce_damage: int = 0          # and bounces once
    bounce_z: float = 0.0           # after coming down here
    zones: Optional[Dict[int, int]] = None  # DOA4 floor tag -> DOA2U zone: 6 a ledge throw's strip, 7 the fall goes on
    next: Tuple[Dict[str, object], ...] = ()
    poles: Tuple[Tuple[float, float, float], ...] = ()  # x, z, radius: thin things to be knocked into, wall ids POLES on
    # shortcut: DOA4's floor lies some 0.1 m in the sand, and DOA2U's fighters lie flatter than its own: they would vanish.
    lift: float = 0.0
    downhill: Optional[Point] = None  # a slope's direction: beside its floor it goes on, at the same height and zone
    spare: int = 2                  # cells kept around what is in play
    origin: Tuple[float, float, float] = (0.0, 0.0, 0.0)  # where the converted stage's own is, in DOA4's space
    # x0, x1, z0, z1: thin walls inside the arena. The game looks for a wall only where the floor's zone is OUTSIDE
    # (0x146a60), so every cell that one touches is, but it keeps the height for a body that goes over.
    solids: Tuple[Tuple[float, float, float, float], ...] = ()


# Seaside Market (stage 0x0e) and the beach below it (0x16), in one set of coordinates. The bind functions are 0x82632928,
# 0x82632af8, 0x826454a8 and 0x82645660, the fight starts 0x82c55770, the next areas 0x82633148 and 0x82661028.
_BEACH_NEXT = ({"to": 4},)
# The palms are 0x82f4e850.
_BEACH = Level(0, 0xB6, 0x135, 0x96, (-46, 58, -66, 8), 512.0, ((18.0, -26.0),), next=_BEACH_NEXT, lift=0.08, poles=(
    (22.573, -26.425, 0.25), (10.324, -26.441, 0.25), (-0.15, -26.88, 0.25), (-9.55, -27.961, 0.25)))
# The awning has no zone in DOA4, whose fighters bounce on from it, past its edge. North bound -9 covers railing #49 (z=-9.65).
# bounce_z is DOA4's own landing spot (0x82645e90), though the only call that was found (0x82414040) is never reached.
_AWNING = Level(1, 4, 2, 0, (6, 36, -21, -9), 1024.0, allow_fall=True, bounce_damage=20, zones={0: 7}, next=_BEACH_NEXT,
                bounce_z=-17.0, downhill=(0.0, -1.0))
AREAS: Dict[str, Tuple[Level, ...]] = {
    # Casino Street (stage 0x11): the whole road. Its walls are two-sided along the median, 0.48 m apart, and leave the
    # crosswalk open. The other starts are inside the median, for its floor's height.
    "CP": (Level(0, 0x7B, 0xE4, 0xBE, (-14, 6, -25, 21), 1024.0, ((0.0, 0.0), (-4.5, -12.0), (-4.5, -3.0), (-4.5, 10.0)),
                 origin=(4.4, 0.1, 0.0), solids=((-4.64, -4.16, -15.77, 0.42), (-4.64, -4.16, 5.64, 15.18))),),
    "MK": (
        # The body of a ledge throw is held at the floor's height until 2.5 m past the ledge, and fell 1.3 m at the grid's end.
        Level(0, 0x119, 0x1C1, 0x196, (-52, 48, -24, 58), 768.0,
              ((-0.67, -0.25),), max_x=22.7, spare=10,
              # shortcut: DOA4 sends a body past z = -13 to the beach at once (0x82633148). DOA2U's are that far out, but
              # still over the stairs, when they sink below the street. All land on the stairs, whose floor goes on.
              next=({"to": 3, "min_x": 4.0}, {"to": 1})),
        Level(1, 0x10, 0xE, 0x17, (-19, 11, -32, 0), 512.0, allow_fall=True, zones={6: 6, 7: 7}, next=({"to": 2},),
              downhill=(-0.2281, -0.9736)),
    ),
    # By DOA4's area numbers. Every one but the awning is the beach.
    "MK2": (_BEACH, _BEACH, _BEACH, _AWNING, _BEACH, _BEACH),
    # Temple Hall (stage 0x1e), bound by 0x826e64b8: its walls go around the pillars.
    "TS2": (Level(0, 0x12, 0x18, 0x8B, (-20, 20, -18, 18), 1024.0, ((0.0, 0.0),)),),
}
# Where a fight can start: x, z, heading, distance (0x82c55770, the Dojo's 0x82c557c0). None starts on the beach.
STARTS = {"MK": ((-0.67, -0.25, 0x0000, 2.0), (-1.6, -2.97, 0xC000, 2.0), (-0.3, -2.73, 0x4E38, 2.0),
                 (-13.3, 4.11, 0xC000, 2.0), (16.69, -2.35, 0x8000, 2.0)),
          "NY": ((1.5, -0.9, 0x8000, 2.0), (2.02, -1.32, 0x4000, 2.0))}


class _Wall(NamedTuple):
    a: Point
    b: Point
    kind: int
    ident: int


class _Chunk(NamedTuple):
    vertices: List[Tuple[float, float, float]]
    triangles: List[Tuple[int, int, int, int]]
    corners: List[Point]
    walls: List[Tuple[int, ...]]


def _read_chunk(dat: bytes, level: Level) -> _Chunk:
    base = struct.unpack_from(">I", dat, 4 * level.chunk)[0]
    offsets = struct.unpack_from(">10I", dat, base)

    def rows(table: int, layout: str, size: int, count: int):
        return [struct.unpack_from(layout, dat, base + offsets[table] + size * i) for i in range(count)]

    walls = rows(4, ">3H6B", 12, level.walls)
    corners = rows(3, ">3f", 12, max((max(wall[:2]) for wall in walls), default=-1) + 1)
    ox, oy, oz = level.origin
    return _Chunk([(x - ox, y - oy, z - oz) for x, y, z in rows(0, ">3f", 16, level.vertices)],
                  rows(1, ">4H", 8, level.triangles), [(x - ox, z - oz) for x, _, z in corners], walls)


def _wall_kind(wall: Sequence[int], open_groups: int) -> int:
    """The type a wall has while these groups are open (DOA4 0x825435e8); 0 is none."""
    closed, opened, _, group, other = wall[3:8]

    def is_open(g: int) -> bool:
        return g > 0 and bool(open_groups >> (g - 1) & 1)

    if group == other:
        return closed if group == 0 or is_open(group) else 0
    if is_open(group):
        return 0 if is_open(other) else closed
    return opened if is_open(other) else 0


def _walls(chunk: _Chunk, open_groups: int) -> List[_Wall]:
    """What stops a fighter, each wall in the order that has the arena on its left."""
    out = []
    for wall in chunk.walls:
        kind = _wall_kind(wall, open_groups)
        if kind < 0xF or kind == 0xFE:
            continue
        a, b = chunk.corners[wall[0]], chunk.corners[wall[1]]
        if 0x4000 < (wall[2] - _yaw(a, b)) & 0xFFFF < 0xC000:
            a, b = b, a
        out.append(_Wall(a, b, kind, wall[5]))
    return out


def _yaw(a: Point, b: Point) -> int:
    return round(math.atan2(a[1] - b[1], b[0] - a[0]) * 65536 / math.tau) & 0xFFFF


def _cells(low: float, high: float, origin: float, count: int) -> range:
    """The grid lines between two places."""
    return range(max(math.ceil((low - origin) / CELL - 1e-5), 0), min(math.floor((high - origin) / CELL + 1e-5) + 1, count))


def _heights(triangle: Triangle, box, width: int, height: int) -> Iterator[Tuple[Tuple[int, int], float]]:
    """A triangle's height at each grid point under or over it."""
    (ax, ay, az), (bx, by, bz), (cx, cy, cz) = triangle
    d = (bx - ax) * (cz - az) - (cx - ax) * (bz - az)
    if abs(d) < 1e-7:
        return
    for i in _cells(min(ax, bx, cx), max(ax, bx, cx), box[0], width):
        x = box[0] + i * CELL - ax
        for j in _cells(min(az, bz, cz), max(az, bz, cz), box[2], height):
            z = box[2] + j * CELL - az
            u, v = (x * (cz - az) - (cx - ax) * z) / d, ((bx - ax) * z - x * (bz - az)) / d
            if min(u, v) >= -1e-6 and u + v <= 1 + 1e-6:
                yield (i, j), ay + u * (by - ay) + v * (cy - ay)


def _floor(chunk: _Chunk, box, width: int, height: int) -> Dict[Tuple[int, int], Tuple[float, int]]:
    """The highest floor over each grid point, and its tag."""
    floor: Dict[Tuple[int, int], Tuple[float, int]] = {}
    for *corners, tag in chunk.triangles:
        for at, y in _heights(tuple(chunk.vertices[i] for i in corners), box, width, height):
            if at not in floor or y > floor[at][0]:
                floor[at] = y, tag >> 8
    return floor


def _side(a: Point, b: Point, p: Point) -> float:
    return (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])


def _blocked_steps(walls: Sequence[_Wall], box, width: int, height: int) -> set:
    """The steps between neighbouring grid points, as (i, j, di, dj), that a wall crosses."""
    blocked = set()
    for a, b, *_ in walls:
        (x0, x1), (z0, z1) = sorted((a[0], b[0])), sorted((a[1], b[1]))
        for i in _cells(x0 - CELL, x1 + CELL, box[0], width):
            for j in _cells(z0 - CELL, z1 + CELL, box[2], height):
                p = box[0] + i * CELL, box[2] + j * CELL
                for di, dj in ((1, 0), (0, 1)):
                    q = p[0] + di * CELL, p[1] + dj * CELL
                    if (_side(a, b, p) < 0) != (_side(a, b, q) < 0) and _side(p, q, a) * _side(p, q, b) <= 0:
                        blocked |= {(i, j, di, dj), (i + di, j + dj, -di, -dj)}
    return blocked


def _reached(floor, blocked, starts) -> set:
    seen = {start for start in starts if start in floor}
    todo = list(seen)
    while todo:
        i, j = todo.pop()
        for di, dj in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            there = i + di, j + dj
            if there in floor and there not in seen and (i, j, di, dj) not in blocked:
                seen.add(there)
                todo.append(there)
    return seen


def _spread(heights: Dict[Tuple[int, int], float], width: int, height: int) -> None:
    """Carry the heights outward: the game blends four cells (0x146e90), so an empty one would pull down the floor
    beside a wall."""
    edge = list(heights)
    while edge:
        ring = {}
        for i, j in edge:
            for there in ((i + di, j + dj) for di in (-1, 0, 1) for dj in (-1, 0, 1)):
                if there in heights or there in ring or not (0 <= there[0] < width and 0 <= there[1] < height):
                    continue
                near = [heights[k] for di in (-1, 0, 1) for dj in (-1, 0, 1)
                        if (k := (there[0] + di, there[1] + dj)) in heights]
                ring[there] = sum(near) / len(near)
        heights.update(ring)
        edge = list(ring)


def _widen(floor: Dict[Tuple[int, int], Tuple[float, int]], width: int, height: int, level: Level,
           ground: Sequence[Triangle]) -> None:
    """Carry a slope's floor sideways and past its end, so that a body that leaves it still tumbles down to where the
    fall goes on. Where the ground that is seen there is up to BANK higher the floor goes up to it, one meter up for
    each one out, or the body would sink in."""
    downhill = level.downhill
    seen: Dict[Tuple[int, int], List[float]] = {}
    for triangle in ground:
        for at, y in _heights(triangle, level.box, width, height):
            seen.setdefault(at, []).append(y)

    def across(i: int, j: int) -> float:
        return i * downhill[1] - j * downhill[0]

    def row(i: int, j: int) -> int:
        return round(i * downhill[0] + j * downhill[1])

    rows: Dict[int, List[Tuple[float, int]]] = {}
    sides: Dict[int, List[float]] = {}
    for at, cell in floor.items():
        rows.setdefault(row(*at), []).append(cell)
        sides.setdefault(row(*at), []).append(across(*at))
    last = max(rows)
    for i in range(width):
        for j in range(height):
            here = min(row(i, j), last)
            if (i, j) not in floor and (cells := rows.get(here)):
                tags = [tag for _, tag in cells]
                y, tag = sum(y for y, _ in cells) / len(cells), max(set(tags), key=tags.count)
                if tag not in (level.zones or {}):
                    s, edges = across(i, j), sides[here]
                    out = CELL * max(min(edges) - s, s - max(edges), 0.0)
                    y = max([y] + [min(top, y + out) for top in seen.get((i, j), ()) if top < y + BANK])
                floor[i, j] = y, tag


def _touches(wall: _Wall, play: set, min_x: float, min_z: float) -> bool:
    steps = max(2, int(math.dist(wall.a, wall.b) / 0.1))
    for k in range(steps + 1):
        x, z = (a + (b - a) * k / steps for a, b in zip(wall.a, wall.b))
        i, j = int((x - min_x) / CELL), int((z - min_z) / CELL)
        if any((i + di, j + dj) in play for di in range(-1, 3) for dj in range(-1, 3)):
            return True
    return False


def _lane(chunk: _Chunk, level: Level) -> Optional[Tuple[float, float, float, float]]:
    """The direction across a slope, and how far a falling body may be along it to stay on DOA4's floor."""
    if level.downhill is None:
        return None
    across = (-level.downhill[1], level.downhill[0])
    at = [chunk.vertices[i][0] * across[0] + chunk.vertices[i][2] * across[1]
          for a, b, c, tag in chunk.triangles if tag >> 8 not in (level.zones or {}) for i in (a, b, c)]
    # shortcut: a chosen meter from the edge, as a body that rolls lies across the slope.
    return (*across, min(at) + 1.0, max(at) - 1.0) if at else None


def build_level(dat: bytes, level: Level, ground: Sequence[Triangle] = ()) -> Tuple[bytes, Dict[str, object]]:
    """One sub-area of collision.bin and the numbers stage.json gives with it, and "wall_runs": where the walls of each of
    DOA4's ids are, as (first, count), and "corners": the places (x, z) that the walls join."""
    chunk, box = _read_chunk(dat, level), level.box
    width, height = (round((box[k + 1] - box[k]) / CELL) + 1 for k in (0, 2))
    floor = _floor(chunk, box, width, height)
    # Where a stall stands is out of reach until it breaks, but its floor and what is behind it are there from the start.
    broken = _walls(chunk, ALL_OPEN)
    walls = _walls(chunk, AT_START)
    walls += [wall for wall in broken if wall not in walls]
    for i, (x, z, r) in enumerate(level.poles):
        ring = ((x - r, z - r), (x + r, z - r), (x + r, z + r), (x - r, z + r))
        walls += [_Wall(ring[k - 1], ring[k], 0x12, POLES + i) for k in range(4)]
    play = set(floor)
    if level.starts:
        starts = [(round((x - box[0]) / CELL), round((z - box[2]) / CELL)) for x, z in level.starts]
        play = _reached(floor, _blocked_steps(broken, box, width, height), starts)

    # Keep what is in play, with some cells to spare, or a slope's whole box.
    i0, i1 = (0, width) if level.downhill else (
        max(min(i for i, _ in play) - level.spare, 0), min(max(i for i, _ in play) + level.spare + 1, width))
    j0, j1 = (0, height) if level.downhill else (
        max(min(j for _, j in play) - level.spare, 0), min(max(j for _, j in play) + level.spare + 1, height))
    width, height = i1 - i0, j1 - j0
    min_x, min_z = box[0] + i0 * CELL, box[2] + j0 * CELL
    floor = {(i - i0, j - j0): floor[i, j] for i, j in play}
    heights = {at: y for at, (y, _) in floor.items()}
    if level.downhill:
        _widen(floor, width, height, level, ground)
        heights = {at: y for at, (y, _) in floor.items()}
    heights = {at: y + level.lift for at, y in heights.items()}
    base_y = math.floor(min(heights.values()) * 4) / 4
    top = max(heights.values()) + 4.0
    _spread(heights, width, height)
    cells = bytearray()
    for i in range(width):
        for j in range(height):
            x, z = min_x + i * CELL, min_z + j * CELL
            solid = any(x0 < x + CELL and x < x1 and z0 < z + CELL and z < z1 for x0, x1, z0, z1 in level.solids)
            zone = (level.zones or {}).get(floor[i, j][1], 0) if (i, j) in floor and not solid else OUTSIDE
            value = round((heights[i, j] - base_y) * level.height_scale)
            if not 0 <= value < 0x1000:
                raise ValueError(f"floor height {heights[i, j]:.2f} does not fit height_scale {level.height_scale}")
            cells += struct.pack("<H", zone << 12 | value)
    cells += bytes(-len(cells) % 4)

    # The stalls come first, and each wall id's segments in a run, for props that break.
    kept = sorted((wall for wall in walls if max(wall.a[0], wall.b[0]) <= level.max_x
                   and (level.downhill or _touches(wall, floor.keys(), min_x, min_z))),
                  key=lambda wall: (wall.kind != STALL_FRONT, wall.ident))
    runs: Dict[int, Tuple[int, int]] = {}
    for index, wall in enumerate(kept):
        first, count = runs.get(wall.ident, (index, 0))
        if index == first + count:
            runs[wall.ident] = first, count + 1
    corners: Dict[Point, int] = {}
    segments = b""
    for a, b, kind, _ in kept:
        ends = [corners.setdefault((round(x, 4), round(z, 4)), len(corners)) for x, z in (a, b)]
        segments += struct.pack("<3HBB", *ends, _yaw(a, b), WALL_TYPES[kind], 0)
    vertices = b"".join(struct.pack("<3f", x, top, z) for x, z in corners)
    at = 16 + len(cells)
    data = struct.pack("<4I", 16, at, at + len(vertices), at + len(vertices) + len(segments)) + cells + vertices + segments
    return data + bytes(-len(data) % 16), {
        "grid_w": width, "grid_h": height, "cell_size": CELL, "height_scale": level.height_scale, "base_y": base_y,
        "min_x": min_x, "min_z": min_z, "max_x": min_x + (width - 1) * CELL, "max_z": min_z + (height - 1) * CELL,
        "wall_count": len(kept), "allow_fall": level.allow_fall, "wall_runs": runs, "corners": list(corners),
        **({"bounce_damage": level.bounce_damage, "bounce_z": level.bounce_z} if level.bounce_damage else {}),
        **({"lane": lane} if (lane := _lane(chunk, level)) else {}),
        # A throw into a wall of type 0x27 becomes the throw made for it; at the Crash Club's 0x25 it does not (0x824e9920).
        **({"danger_walls": True, "danger_slam": True, "danger_throws": True} if any(WALL_TYPES[wall.kind] == DANGER for wall in kept) else {}),
    }


def build_collision(dat: bytes, areas: Sequence[Level],
                    ground: Sequence[Triangle] = ()) -> Tuple[bytes, List[Dict[str, object]]]:
    """collision.bin and stage.json's "areas". Areas that are the same level share its data. ground is what is drawn and
    lies flat, for the sides of a slope."""
    levels = list(dict.fromkeys(level.chunk for level in areas))
    built = [build_level(dat, next(level for level in areas if level.chunk == chunk), ground) for chunk in levels]
    table, parts = [], b""
    head = 4 * _whole_row(len(levels))
    for data, _ in built:
        table.append(head + len(parts))
        parts += data
    rows = []
    for level in areas:
        index = levels.index(level.chunk)
        rows.append({"subarea_index": index, **built[index][1], **({"next": list(level.next)} if level.next else {})})
    return struct.pack(f"<{head // 4}I", *table, *[0] * (head // 4 - len(table))) + parts, rows


def _whole_row(value: int) -> int:
    return (value + 3) & ~3
