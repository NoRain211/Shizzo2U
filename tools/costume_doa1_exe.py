# SPDX-License-Identifier: GPL-3.0-or-later
"""Read Dead or Alive 1 Ultimate's costume tables from DOA2U Disc 2's Doa1.xbe.

DOA1U's .xpr files hold only meshes and textures. Skeletons, hair and cloth
chains, spare hands and chest shapes live in the executable, in tables indexed
by fighter and costume number.
"""
from dataclasses import dataclass, field
import hashlib
import struct

try:
    import numpy as np
except ImportError:
    np = None

from costume_format import require_numpy

XBE_SHA256 = "938b6017aecbecacec39ddee93c8faa91d2fbacd972a317606ee7562c7653108"

# DOA1U fighter code -> (fighter number, costume count).
DOA1_FIGHTERS = {
    "zac": (0, 5),
    "tin": (1, 7),
    "jan": (2, 5),
    "ryu": (4, 5),
    "kas": (5, 9),
    "gen": (6, 5),
    "sam": (8, 5),
    "tra": (10, 1),
    "rai": (11, 2),
    "lei": (12, 9),
}

FILE_NUMBERS = 0x2C5460   # u8[fighter * 9 + costume]: .xpr number + 1
RIGS = 0x2DE950           # ptr[fighter * 9 + costume] -> node pointers, 0 ends
CHAINS = 0x2B2668         # ptr[costume * 16 + fighter] -> {u8 links, bone, type, vertex[links]}
CHAIN_LIMITS = 0x2B2E98   # ptr[costume * 16 + fighter] -> s32[4] per swinging node
CHAIN_TYPES = 0x2B2320    # 0x18 bytes: {u8 stiffness, ..., f32 gravity, f32 bias[3], ...}
SKIRTS = 0x2BA648         # 12 bytes: {u8 fighter, costume, ..., config ptr}, 0xFF ends
CHESTS = {1: 0x2B90A0, 5: 0x2B6248, 10: 0x2B9810, 12: 0x2B7D58}  # fighter -> ptr[10][9 costumes]
CHAIN_STATIC, CHAIN_SKIRT = 0, 5
ROOT_VERTEX = 0xFF        # the chain hangs from its node, not from a chest vertex
NO_NODE = 0xFFFFFFFF
FLIP_YZ = (1.0, -1.0, -1.0)  # chest and skirt tables keep the arcade version's axis signs


class Exe:
    """Doa1.xbe addressed by virtual address."""

    def __init__(self, data):
        if hashlib.sha256(data).hexdigest() != XBE_SHA256:
            raise ValueError("Doa1.xbe is not the unmodified file from DOA2U's Disc 2")
        self._data = data
        base = struct.unpack_from("<I", data, 0x104)[0]
        count, headers = struct.unpack_from("<2I", data, 0x11C)
        self._sections = [struct.unpack_from("<4I", data, headers - base + 0x38 * i + 4) for i in range(count)]

    def raw(self, address, size):
        for start, length, offset, stored in self._sections:
            if start <= address and address + size <= start + length:
                at = address - start
                # The rest of a section is zero-filled memory with no bytes in the file.
                return self._data[offset + at:offset + min(at + size, stored)].ljust(size, b"\0")
        raise ValueError(f"Doa1.xbe has no data at {address:#x}")

    def read(self, layout, address):
        layout = "<" + layout
        return struct.unpack(layout, self.raw(address, struct.calcsize(layout)))

    def u32(self, address):
        return self.read("I", address)[0]

    def points(self, address, count):
        return np.array(self.read(f"{3 * count}f", address), dtype=float).reshape(-1, 3)


@dataclass
class Node:
    obj: int
    pos: object
    children: list = field(default_factory=list)


@dataclass
class Link:
    obj: int
    pos: object
    limits: tuple  # lowest and highest angle around X, then around Z; 0x10000 is a full turn


@dataclass
class Chain:
    bone: int
    links: list
    vertex: object     # chest vertex the chain hangs from, or None
    stiffness: int = 0
    gravity: float = 0.0
    bias: object = None
    spring: object = None  # PlayStation only: (rest angle around X, around Z, share of the way back per frame)


@dataclass
class Costume:
    stem: str          # .xpr name; not always the costume number (tin03 and tin04 are swapped)
    fighter: str
    bones: list        # Node per bone 0..14
    hands: dict        # {5 (left) or 11 (right): {shape code: object}}
    chest: object      # {"index", "rest", "a", "b"} or None
    chains: list       # swinging chains, skirts excluded
    skirt: object      # (bone, object, [(root, [vertex row])]) or None


def _nodes(exe, address):
    out = []
    while address not in (0, NO_NODE):
        obj, *values = exe.read("I3f3I3f2I", address)
        out.append(Node(obj, np.array(values[:3]), _nodes(exe, values[9])))
        address = values[10]
    return out


def _rig(exe, table):
    slots = []
    while (address := exe.u32(table)) != 0:
        slots.append(None if address == NO_NODE else _nodes(exe, address)[0])
        table += 4
    return slots


def _chest(exe, fighter, number):
    if fighter not in CHESTS:
        return None
    tables = [exe.u32(CHESTS[fighter] + 4 * (number + 9 * k)) for k in range(10)]
    if not tables[0]:
        return None
    count = exe.raw(tables[4], 1)[0]
    index = np.array(exe.read(f"{count}H", tables[5]), dtype=int)
    index[0] &= 0x7FFF  # flag: the list is already resolved to vertex numbers
    rest, a, b = (exe.points(tables[k], count) * FLIP_YZ for k in (6, 7, 8))
    return {"index": index, "rest": rest, "a": a, "b": b}


def _skirt_strands(exe, fighter, number):
    row = SKIRTS
    while exe.raw(row, 2) != bytes((fighter, number)):
        row += 12
        if exe.raw(row, 1)[0] == 0xFF:
            raise ValueError("a skirt has no strand table")
    config = exe.u32(row + 8)
    rows, roots = exe.u32(config + 0x34), exe.u32(config + 0x40)
    strands = []
    for i in range(exe.raw(config + 5, 1)[0]):
        vertices = exe.read("4H", rows + 8 * i)
        # The low byte names one of two vertices sharing a position.
        strands.append((exe.points(roots + 12 * i, 1)[0] * (1, 1, -1), [v & 0xFF for v in vertices[1:]]))
    return strands


def _chains(exe, fighter, number, bones):
    # The chain table walks every node below a bone, depth first.
    nodes = []

    def walk(children, bone):
        for node in children:
            nodes.append((bone, node))
            walk(node.children, bone)

    for bone, root in enumerate(bones):
        walk(root.children, bone)

    row = 4 * (number * 16 + fighter)
    table, limits = exe.u32(CHAINS + row), exe.u32(CHAIN_LIMITS + row)
    chains, skirt, at = [], None, 0
    while table and exe.raw(table, 1)[0]:
        count, bone, kind, vertex = exe.raw(table, 4)
        table += 3 + count
        links = []
        for _ in range(count):
            node_bone, node = nodes[at]
            if node_bone != bone:
                raise ValueError("a chain table does not match its skeleton")
            links.append(Link(node.obj, node.pos, exe.read("4i", limits + 16 * at)))
            at += 1
        if kind == CHAIN_SKIRT:
            skirt = (bone, links[0].obj, _skirt_strands(exe, fighter, number))
        elif kind != CHAIN_STATIC:
            record = CHAIN_TYPES + 0x18 * kind
            gravity, *bias = exe.read("4f", record + 4)
            chains.append(Chain(bone, links, None if vertex == ROOT_VERTEX else vertex,
                                exe.raw(record, 1)[0], gravity, np.array(bias)))
    return chains, skirt


def read_costumes(data):
    """Every DOA1U costume described by Doa1.xbe, as {.xpr stem: Costume}."""
    require_numpy()
    exe = Exe(data)
    out = {}
    for code, (fighter, count) in DOA1_FIGHTERS.items():
        for number in range(count):
            row = fighter * 9 + number
            stem = f"{code}{exe.raw(FILE_NUMBERS + row, 1)[0] - 1:02d}"
            slots = _rig(exe, exe.u32(RIGS + 4 * row))
            bones = slots[:15]
            hands = {}
            for bone, spare in ((11, 15), (5, 20)):
                spares = {shape: slots[spare + shape - 1] for shape in range(1, 6)}
                hands[bone] = {0: slots[bone].obj, **{k: n.obj for k, n in spares.items() if n is not None}}
            chains, skirt = _chains(exe, fighter, number, bones)
            out[stem] = Costume(stem, code, bones, hands, _chest(exe, fighter, number), chains, skirt)
    return out
