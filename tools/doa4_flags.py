#!/usr/bin/env python3
"""The waving flags of Seaside Market: a small cloth in the market's wind, as poses of a loop that closes.

DOA4 runs its cloth solver (0x82346f78) on them each update. This one is fitted to what that does: a point keeps a fifth
of its speed, the wind pushes a cloth more the more it faces it, and only the threads along both edges hold it.
"""

from __future__ import annotations

import math
from typing import List, Sequence, Tuple

Vector = Tuple[float, float, float]

LOOP = 720  # updates: 2 turns of the wind's heading, 3 gusts and 6 of its rise and fall
_SEAM = 90  # updates in which the end of the loop goes over into its start
_KEEPS, _FACING, _ALONG = 0.2, 0.8, 0.2
_THREAD, _STRETCH, _TAUT, _PASSES = 0.8, 1.06, 0.4, 12


def wind(update: int) -> Vector:
    """The market's wind (0x82e73e98), metres per update squared. DOA4's gusts are 235 to 270 updates long, at random."""
    def swing(period: int) -> float:
        return abs(2.0 * (update % period) / period - 1.0)  # 1 at the start, 0 halfway

    heading, rise = math.radians(67.5 - 45.0 * swing(360)), math.radians(45.0 - 90.0 * swing(120))
    force = 0.007 + 0.0185 * abs(math.sin(math.pi * update / 240))
    return force * math.cos(rise) * math.sin(heading), force * math.sin(rise), force * math.cos(rise) * math.cos(heading)


def simulate(rest: Sequence[Vector], columns: int, pins: Sequence[int], gravity: float, catch: float, winds) -> List[List[Vector]]:
    """Where the points of a cloth are after each update. rest: its points in the world, row by row, columns to a row."""
    count, held = len(rest), set(pins)
    points, speeds = [list(p) for p in rest], [[0.0, 0.0, 0.0] for _ in rest]
    around, threads = [], []
    for i in range(count):
        column = i % columns
        left, right = i - (column > 0), i + (column < columns - 1)
        above, below = i - columns if i >= columns else i, i + columns if i + columns < count else i
        around.append((left, right, above, below))
        for j in {right, below} - {i}:
            free = (i not in held) + (j not in held)
            if free:
                threads.append((i, j, math.dist(rest[i], rest[j]), (i not in held) / free, (j not in held) / free))
    out = []
    for wx, wy, wz in winds:
        pushes = []
        for left, right, above, below in around:
            (ax, ay, az), (bx, by, bz), (cx, cy, cz), (dx, dy, dz) = points[left], points[right], points[above], points[below]
            ux, uy, uz, vx, vy, vz = bx - ax, by - ay, bz - az, dx - cx, dy - cy, dz - cz
            nx, ny, nz = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
            faces = (_FACING - _ALONG) * (wx * nx + wy * ny + wz * nz) / max(nx * nx + ny * ny + nz * nz, 1e-12)
            pushes.append((catch * (_ALONG * wx + faces * nx), catch * (_ALONG * wy + faces * ny) - gravity,
                           catch * (_ALONG * wz + faces * nz)))
        for i, (point, speed, push) in enumerate(zip(points, speeds, pushes)):
            if i not in held:
                for k in range(3):
                    speed[k] = speed[k] * _KEEPS + push[k]
                    point[k] += speed[k]
        for _ in range(_PASSES):
            for i, j, length, mine, other in threads:
                a, b = points[i], points[j]
                dx, dy, dz = b[0] - a[0], b[1] - a[1], b[2] - a[2]
                now = math.sqrt(dx * dx + dy * dy + dz * dz)
                pull = (_THREAD * (now - length) + _TAUT * max(now - length * _STRETCH, 0.0)) / now
                a[0] += dx * pull * mine
                a[1] += dy * pull * mine
                a[2] += dz * pull * mine
                b[0] -= dx * pull * other
                b[1] -= dy * pull * other
                b[2] -= dz * pull * other
        out.append([(p[0], p[1], p[2]) for p in points])
    return out


def loop(rest: Sequence[Vector], columns: int, pins: Sequence[int], gravity: float, catch: float, poses: int) -> List[List[Vector]]:
    """Evenly spaced poses of a loop, from the second time round, when the cloth has left its rest."""
    course = simulate(rest, columns, pins, gravity, catch, [wind(update) for update in range(2 * LOOP)])
    out = []
    for update in range(0, LOOP, LOOP // poses):
        late = max(0.0, 1.0 - (LOOP - update) / _SEAM)
        out.append([tuple(a + (b - a) * late for a, b in zip(p, q)) for p, q in zip(course[LOOP + update], course[update])])
    return out


def normals(points: Sequence[Vector], columns: int) -> List[Vector]:
    """The side a cloth shows, for rows that go down and columns that go to the right."""
    out = []
    for i in range(len(points)):
        column = i % columns
        a, b = points[i - (column > 0)], points[i + (column < columns - 1)]
        c, d = points[i - columns if i >= columns else i], points[i + columns if i + columns < len(points) else i]
        (ux, uy, uz), (vx, vy, vz) = (tuple(q - p for p, q in zip(*pair)) for pair in ((a, b), (d, c)))
        n = uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx
        length = math.hypot(*n) or 1.0
        out.append((n[0] / length, n[1] / length, n[2] / length))
    return out
