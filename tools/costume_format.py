# SPDX-License-Identifier: GPL-3.0-or-later
"""Shared container, decryption, pose, physics-pool and slot helpers for costume importers.

Pure Python standard library so tools/ unit tests and discovery run without
third-party packages; geometry converters import numpy lazily when converting.
"""
from array import array
from concurrent.futures import ProcessPoolExecutor
import json
import os
from pathlib import Path
import random
import re
import shutil
import struct
import sys
import tempfile

try:
    import numpy as np
except ImportError:
    np = None

# DOA2U fighter code -> (character ID, stock groups when every costume is unlocked).
FIGHTERS = {
    "zac": (0, 8),
    "tin": (1, 16),
    "jan": (2, 8),
    "ein": (3, 7),
    "ryu": (4, 9),
    "kas": (5, 20),
    "gen": (6, 8),
    "hel": (7, 13),
    "leo": (8, 7),
    "bas": (9, 8),
    "lei": (12, 20),
    "aya": (13, 20),
    "tng": (17, 3),
    "kor": (21, 14),
    "bay": (24, 6),
}

# The DOA4 importer also targets optional fighters. DOA3 uses the stock roster.
OPTIONAL_FIGHTERS = {
    "cri": (20, 5),
}
ALL_FIGHTERS = {**FIGHTERS, **OPTIONAL_FIGHTERS}

# DOA3 character prefixes that map onto a DOA2U host fighter.
DOA3_ALIASES = {
    "hik": "hel",
    "sam": "bay",
    "bay": "leo",
    "nin": "ein",
    "kte": "ein",
    "alp": "kas",
}

# Runtime container limits enforced by DOA2.xbe and recomp-runtime/big_xpr.h.
XPR_SLOT_LIMIT = 0x200000
XPR_DATA_LIMIT = 0x800000
CAT_LIMIT = 0xC0000
PHYSICS_POOL_LIMIT = 0xC800
MAX_EXTRA_SLOTS = 160  # RECOMP_EXTRA_COSTUME_SLOTS
DOA4_MANIFEST = "._doa4_manifest.json"  # in the costumes folder of each mod import_doa4_costumes.py wrote
MAX_CHAIN_LINKS = 16
SLOT_OBJECTS = 128  # g_fighter_slot_objects (0x00eb34a0) is u32[4][128]


def u32(data, offset):
    return struct.unpack_from("<I", data, offset)[0]


def u16(data, offset):
    return struct.unpack_from("<H", data, offset)[0]


def f32s(data, offset, count):
    return struct.unpack_from(f"<{count}f", data, offset)


def require_numpy():
    if np is None:
        raise ImportError("numpy is required to convert costumes; install it with: pip install numpy")
    return np


def matmul(a, b):
    """`a @ b` without the matrix library, whose last bit depends on the CPU.

    Netplay takes costumes for the same only when their files are identical.
    """
    out = a[:, 0, None] * b[0]
    for k in range(1, len(b)):
        out = out + a[:, k, None] * b[k]
    return out


def remap_model_object(model, obj):
    """Map an original combined DOA4 object index to the pruned output index."""
    mapping = getattr(model, "obj_map", None)
    return obj if mapping is None else mapping[obj]


def rgba8(color):
    return sum(int(max(0.0, min(1.0, c)) * 255.0 + 0.5) << (8 * i) for i, c in enumerate(color))


def run_parallel(worker, tasks, jobs):
    """Run `worker` across `tasks` in parallel when `jobs > 1` and there are multiple tasks."""
    if jobs <= 1 or len(tasks) <= 1:
        return [worker(t) for t in tasks]
    with ProcessPoolExecutor(max_workers=min(jobs, len(tasks))) as pool:
        return list(pool.map(worker, tasks))


def host_of_doa3(name):
    """Return the DOA2U host prefix for a DOA3 costume stem, or None if unsupported."""
    code = name[:3].lower()
    host = DOA3_ALIASES.get(code, code)
    return host if host in FIGHTERS else None


# ---- AFS archive reader -----------------------------------------------------

class AfsReader:
    """Read entries by index or name from an AFS file or bounded disc view."""

    def __init__(self, stream, base=0, size=None, owns_stream=False):
        self._stream = stream
        self._base = base
        self._owns = owns_stream
        if size is None:
            stream.seek(0, 2)
            size = stream.tell() - base
        self.size = size
        stream.seek(base)
        head = stream.read(8)
        if len(head) != 8 or head[:3] != b"AFS":
            self.close()
            raise ValueError("not an AFS archive")
        count = struct.unpack_from("<I", head, 4)[0]
        if count == 0 or count > 0x100000 or 8 + 8 * (count + 1) > size:
            self.close()
            raise ValueError(f"unsupported AFS entry count {count}")
        raw_table = stream.read(8 * count + 8)
        if len(raw_table) != 8 * count + 8:
            self.close()
            raise ValueError("truncated AFS entry table")
        table = struct.unpack(f"<{2 * count + 2}I", raw_table)
        self.entries = [(table[2 * i], table[2 * i + 1]) for i in range(count)]
        names_off, names_len = table[2 * count], table[2 * count + 1]
        if not names_off and self.entries and self.entries[0][0] >= 8:
            if self.entries[0][0] > size:
                self.close()
                raise ValueError("AFS first entry offset exceeds archive size")
            stream.seek(base + self.entries[0][0] - 8)
            raw_ptr = stream.read(8)
            if len(raw_ptr) != 8:
                self.close()
                raise ValueError("truncated AFS name-table pointer")
            names_off, names_len = struct.unpack("<II", raw_ptr)
        self.names = [None] * count
        if names_off:
            if names_len < 48 * count or names_off + 48 * count > size:
                self.close()
                raise ValueError("invalid or truncated AFS name table")
            stream.seek(base + names_off)
            blob = stream.read(48 * count)
            if len(blob) != 48 * count:
                self.close()
                raise ValueError("truncated AFS name table")
            self.names = [
                blob[48 * i:48 * i + 32].split(b"\0", 1)[0].decode("latin1")
                for i in range(count)
            ]
        self._by_name = {}
        for index, name in enumerate(self.names):
            if name:
                self._by_name.setdefault(name.lower(), index)

    @classmethod
    def open_file(cls, path):
        stream = open(path, "rb")
        try:
            return cls(stream, 0, None, owns_stream=True)
        except BaseException:
            stream.close()
            raise

    @classmethod
    def open_disc(cls, source, rel_path):
        """Open an AFS archive inside a disc_source (Xdvdfs or Folder)."""
        found = source.find(rel_path)
        if not found:
            raise FileNotFoundError(f"{rel_path} not found in disc source")
        sector, size = found
        if hasattr(source, "file"):
            return cls(source.file, source.base + sector * 2048, size, owns_stream=False)
        return cls.open_file(source._resolve(rel_path))

    def close(self):
        if self._owns and self._stream is not None:
            self._stream.close()
            self._stream = None

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()

    def find(self, name):
        """Index of `name` (case-insensitive), or None."""
        return self._by_name.get(name.lower())

    def read(self, index):
        off, length = self.entries[index]
        if off + length > self.size:
            raise ValueError(f"AFS entry {index} extends beyond archive")
        self._stream.seek(self._base + off)
        data = self._stream.read(length)
        if len(data) != length:
            raise ValueError(f"truncated AFS entry {index}")
        return data

    def read_named(self, name):
        index = self.find(name)
        if index is None:
            raise KeyError(name)
        return self.read(index)

    def iter_pairs(self, ext_a, ext_b):
        """Yield sorted (stem, index_a, index_b) for lowercase stems with both extensions."""
        ext_a, ext_b = ext_a.lower(), ext_b.lower()
        suffix_a, suffix_b = f".{ext_a}", f".{ext_b}"
        by_stem = {}
        for idx, name in enumerate(self.names):
            if not name:
                continue
            low = name.lower()
            if low.endswith(suffix_a):
                by_stem.setdefault(low[:-len(suffix_a)], {})[ext_a] = idx
            elif low.endswith(suffix_b):
                by_stem.setdefault(low[:-len(suffix_b)], {})[ext_b] = idx
        for stem, exts in sorted(by_stem.items()):
            if ext_a in exts and ext_b in exts:
                yield stem, exts[ext_a], exts[ext_b]


# ---- DOA2U MT19937 decryption -----------------------------------------------

def _mt_keystream_bytes(seed, word_count, new=True):
    """DOA2U's MT19937 word stream plus 0x31415926, packed little-endian."""
    mt = [0] * 624
    mt[0] = seed & 0xFFFFFFFF
    if new:
        for i in range(1, 624):
            prev = mt[i - 1]
            mt[i] = (1812433253 * (prev ^ (prev >> 30)) + i) & 0xFFFFFFFF
    else:
        for i in range(1, 624):
            mt[i] = (69069 * mt[i - 1]) & 0xFFFFFFFF
    # Only the seeding and the added constant are DOA2U's own; the twist and tempering
    # are stock MT19937, which the stdlib runs in C.
    generator = random.Random()
    generator.setstate((3, (*mt, 624), None))
    raw = generator.randbytes(4 * word_count)  # each word little-endian on every host
    if np is not None:
        return (np.frombuffer(raw, "<u4") + np.uint32(0x31415926)).astype("<u4", copy=False).tobytes()
    words = array("I", raw)
    if sys.byteorder != "little":
        words.byteswap()
    out = array("I", [(v + 0x31415926) & 0xFFFFFFFF for v in words])
    if sys.byteorder != "little":
        out.byteswap()
    return out.tobytes()


def doa2u_xor(buf, key, new=True):
    """XOR a buffer's leading 32-bit words with DOA2U's MT19937 keystream."""
    word_count = len(buf) // 4
    if word_count == 0:
        return bytes(buf)
    body_len = 4 * word_count
    stream = _mt_keystream_bytes(key, word_count, new=new)
    if np is not None:
        body = (np.frombuffer(buf, "<u4", word_count) ^ np.frombuffer(stream, "<u4")).astype("<u4", copy=False).tobytes()
    else:
        xored = int.from_bytes(buf[:body_len], "little") ^ int.from_bytes(stream, "little")
        body = xored.to_bytes(body_len, "little")
    return body + bytes(buf[body_len:])


def decrypt_doa2u_xpr(data):
    """Return a plain (unscrambled) copy of a DOA2U .xpr file."""
    if len(data) < 12:
        raise ValueError(f"truncated DOA2U XPR header ({len(data)} bytes)")
    magic, total = struct.unpack_from("<II", data, 0)
    if magic == 0x30525058:
        return bytes(data)
    return b"XPR0" + data[4:12] + doa2u_xor(data[12:total], magic ^ 0x30525058) + data[total:]


def decrypt_doa2u_cat(data):
    """Return a plain (unscrambled) copy of a DOA2U .cat file."""
    if len(data) < 20:
        raise ValueError(f"truncated DOA2U CAT header ({len(data)} bytes)")
    h = struct.unpack_from("<5I", data, 0)
    if h[0] == 0x20:
        return bytes(data)
    length = h[4] or h[3] or h[2] or h[1]
    return struct.pack("<I", 0x20) + data[4:0x14] + doa2u_xor(data[0x14:0x14 + length], h[0] ^ 0x20) + data[0x14 + length:]


def decrypt_doa2u(name, data):
    """Decrypt a DOA2U .xpr or .cat entry by filename extension."""
    low = name.lower()
    if low.endswith(".xpr"):
        return decrypt_doa2u_xpr(data)
    if low.endswith(".cat"):
        return decrypt_doa2u_cat(data)
    raise ValueError(f"unsupported DOA2U costume extension: {name}")


# ---- XPR0 container parser --------------------------------------------------

class Mat:
    pass


class Obj:
    pass


def xpr_resources(data):
    """(kind, offset, size) of each resource record, and the MDL block (offset, size)."""
    hdr = u32(data, 8)
    p = 12
    out = []
    mdl = None
    record_sizes = {0: 12, 1: 12, 2: 20, 3: 12, 4: 20, 5: 20}
    while p + 4 <= hdr:
        t = u32(data, p)
        if t == 0xFFFFFFFF:
            out.append(("end", p, 4))
            break
        if t & 0x80000000:
            size = u32(data, p + 4)
            if data[p + 8:p + 12] == b"MDL\0":
                mdl = (p + 8, size)
            out.append(("user", p, 8 + size))
            p += 8 + size
            continue
        kind = (t >> 16) & 7
        size = record_sizes[kind]
        out.append((kind, p, size))
        p += size
    return out, mdl


def regular_mats(data, q, end):
    out = []
    while q + 0x80 <= end:
        mid, ms = u32(data, q), u32(data, q + 4)
        if not (mid & 0x80000000) or ms != 0x80 + 16 * u32(data, q + 0x64) or q + ms > end:
            break
        m = Mat()
        m.off, m.size, m.id = q, ms, mid
        m.w8, m.wc = u32(data, q + 8), u32(data, q + 12)
        m.bound = f32s(data, q + 16, 4)
        m.colors = f32s(data, q + 32, 17)
        m.ntex = u32(data, q + 0x64)
        m.w68, m.w6c = u32(data, q + 0x68), u32(data, q + 0x6C)
        m.tex = [struct.unpack_from("<4I", data, q + 0x70 + 16 * t) for t in range(m.ntex)]
        m.tail = struct.unpack_from("<4I", data, q + ms - 16)
        out.append(m)
        q += ms
    return out


def compact_mats(data, q, end):
    out = []
    while q + 0x74 <= end:
        mid, size = u32(data, q), 4 * u32(data, q + 4)
        ntex = u32(data, q + 0x68)
        if mid not in (0x80000000, 0x80000001) or ntex > 16 or size < 0x74 or q + size > end:
            break
        r = q + 0x6C + 16 * ntex
        if r + 8 > q + size:
            raise ValueError(f"compact material at {q:#x} overflows declared size {size:#x}")
        nrec, slot = u32(data, r), u32(data, r + 4)
        if r + 8 + 16 * nrec > q + size:
            raise ValueError(f"compact material strips at {q:#x} overflow declared size {size:#x}")
        m = Mat()
        m.off, m.size, m.id = q, size, mid
        m.w8, m.wc = u32(data, q + 8), u32(data, q + 12)
        m.bound = f32s(data, q + 0x10, 4)
        m.w20 = u32(data, q + 0x20)
        m.colors = f32s(data, q + 0x24, 17)
        m.ntex = ntex
        m.tex = [struct.unpack_from("<4I", data, q + 0x6C + 16 * t) for t in range(ntex)]
        m.slot = slot
        m.strips = [struct.unpack_from("<4I", data, r + 8 + 16 * k) for k in range(nrec)]
        out.append(m)
        q += size
    return out


def parse_xpr(data):
    """Parse an Xbox XPR0 costume container (DOA3 compact or DOA2U regular MDL)."""
    res, mdl_info = xpr_resources(data)
    if mdl_info is None:
        raise ValueError("XPR0 has no MDL block")
    mdl, mdlsize = mdl_info
    nobj = u32(data, mdl + 4)
    offs = [u32(data, 0x28 + 4 * i) for i in range(nobj)]
    objs = []
    for i, o in enumerate(offs):
        if data[o:o + 4] != b"OBJ\0":
            raise ValueError(f"expected OBJ header at {o:#x}")
        end = offs[i + 1] if i + 1 < nobj else mdl + mdlsize
        ob = Obj()
        ob.index, ob.off, ob.end = i, o, end
        ob.compact = u32(data, o + 8) != 4
        ob.head = struct.unpack_from("<4I", data, o)
        if ob.compact:
            ob.nw = 0
            ob.slots = [struct.unpack_from("<4I", data, o + 0x10 + 16 * s) for s in range(4)]
            ob.bound = f32s(data, o + 0x50, 4)
            ob.mats = compact_mats(data, o + 0x60, end)
        else:
            ob.nw = u32(data, o + 4)
            ob.slots = [struct.unpack_from("<4I", data, o + 0x20 + 16 * s) for s in range(4)]
            ob.bound = f32s(data, o + 0x10, 4)
            ob.mats = regular_mats(data, o + 0xA0, end)
        objs.append(ob)
    return res, mdl, mdlsize, objs


# ---- DOA2U pose, morph, joint & physics helpers -----------------------------

def cat_section_end(cat, start):
    """End of a DOA2U/DOA3 .cat section: the next section offset above `start`, or EOF."""
    offs = [u32(cat, 4 * i) for i in range(1, 5)] + [len(cat)]
    return min(o for o in offs if o > start)


def read_joints(cat):
    """[(record offset, float block offset, index block offset, obj, a, b)] of section D."""
    d = u32(cat, 16)
    out, q = [], d
    while u32(cat, q):
        r = d + u32(cat, q)
        q += 4
        out.append((r, d + u32(cat, r + 4), d + u32(cat, r), cat[r + 8], cat[r + 9], cat[r + 10]))
    return out


def joint_rotation(cat, fb):
    require_numpy()
    rows = np.frombuffer(cat, "<f4", 24, fb).reshape(6, 4)[:, :3].astype(np.float64)
    return rows[1::2]


def nearest(ref, pts):
    """Distance to, and index of, the closest ref point for each of pts (row-blocked)."""
    require_numpy()
    ref = np.asarray(ref, dtype=np.float64)
    pts = np.asarray(pts, dtype=np.float64)
    n = len(pts)
    if n == 0:
        return np.empty(0, dtype=np.float64), np.empty(0, dtype=np.intp)
    dists = np.empty(n, dtype=np.float64)
    indices = np.empty(n, dtype=np.intp)
    block = 256
    for start in range(0, n, block):
        chunk = pts[start:start + block]
        d = np.linalg.norm(chunk[:, None, :] - ref[None, :, :], axis=2)
        idx = d.argmin(axis=1)
        indices[start:start + len(chunk)] = idx
        dists[start:start + len(chunk)] = d[np.arange(len(chunk)), idx]
    return dists, indices


def strip_sign(v, idx):
    """+1 when a strip's triangles face along stored normals, -1 against, 0 unclear."""
    require_numpy()
    idx = np.asarray(idx)
    a, b, c = idx[:-2], idx[1:-1], idx[2:]
    g = np.cross(v[b, :3] - v[a, :3], v[c, :3] - v[a, :3])
    g[1::2] *= -1
    s = (g * (v[a, 3:6] + v[b, 3:6] + v[c, 3:6])).sum(1)
    total = np.abs(s).sum()
    return 0 if total == 0 or abs(s.sum()) < 0.5 * total else int(np.sign(s.sum()))


def apa_block(template, at):
    """The template's pose-to-shape block ('apa') rebased to sit `at` bytes into section A."""
    p = 0x14
    old = None
    while u32(template, p):
        if u32(template, p + 4) == 6:
            old = u32(template, p)
        p += 8
    if old is None:
        raise ValueError("template has no pose block")
    # Each character has different key counts and in-between chains. The
    # last table header ends the block, after its variable length payload.
    start = 0x14 + old
    pointers = list(range(8, 8 + 4 * u32(template, start + 4), 4))
    tables = [u32(template, start + k) - old for k in pointers]
    size = max(tables) + 20
    if max(u32(template, start + t + k) - old for t in tables for k in (4, 12)) >= size:
        size = u32(template, 8) - start  # an imported Christie has the tables first, and the block last
    block = bytearray(template[start:start + size])
    if block[:4] != b"apa\0":
        raise ValueError("unexpected pose block")
    for t in tables:
        pointers.append(t + 4)
        count, chains = struct.unpack_from("<II", block, t + 8)
        if count:
            pointers.append(t + 12)
            pointers.extend(chains - old + i * 8 + 4 for i in range(count))
    for k in pointers:
        if not old <= u32(block, k) < old + len(block):
            raise ValueError("pose pointer outside block")
        struct.pack_into("<I", block, k, u32(block, k) - old + at)
    return bytes(block)


def apv_sets(cat):
    """DOA2U shape sets: [(mesh, mirrored, pos_idx, [pos...], nrm_idx, [nrm...])]."""
    require_numpy()
    m = u32(cat, 12)
    if cat[m:m + 3] != b"apv":
        return []
    out = []
    for k in range(u32(cat, m + 4)):
        s = m + u32(cat, m + 8 + 4 * k)
        nshapes, mesh, npos, nnrm, table, plist, nlist = struct.unpack_from("<7I", cat, s)
        pidx = np.frombuffer(cat, "<u4", npos, m + plist) // 32
        nidx = (np.frombuffer(cat, "<u4", nnrm, m + nlist) - 12) // 32 if nnrm else np.zeros(0, int)
        pos, nrm = [], []
        for j in range(nshapes):
            po, no = struct.unpack_from("<II", cat, m + table + 8 * j)
            pos.append(np.frombuffer(cat, "<f4", npos * 3, m + po).reshape(-1, 3))
            nrm.append(np.frombuffer(cat, "<f4", nnrm * 3, m + no).reshape(-1, 3) if nnrm else None)
        out.append((mesh & 0x7FFFFFFF, mesh >> 31, pidx, pos, nidx, nrm))
    return out


def pack_apv_section(sets):
    """Serialize DOA2U 'apv' shape sets [(mesh, vi, pos_list, ni, nrm_list)], deduplicating blocks."""
    require_numpy()
    out = bytearray(8 + 32 * len(sets))
    struct.pack_into("<4sI", out, 0, b"apv\0", len(sets))
    written = {}

    def store(values):
        data = np.asarray(values, "<f4").tobytes()
        if data not in written:
            written[data] = len(out)
            out.extend(data)
        return written[data]

    for k, (mesh, vi, pos, ni, nrm) in enumerate(sets):
        has_nrm = len(ni) > 0
        table = len(out)
        out += bytes(8 * len(pos))
        for s in range(len(pos)):
            struct.pack_into(
                "<II", out, table + 8 * s,
                store(pos[s]),
                store(nrm[s]) if has_nrm else 0,
            )
        plist = len(out)
        out += (np.asarray(vi) * 32).astype("<u4").tobytes()
        nlist = len(out) if has_nrm else 0
        if has_nrm:
            out += (np.asarray(ni) * 32 + 12).astype("<u4").tobytes()
        at = 8 + 4 * len(sets) + 28 * k
        struct.pack_into("<I", out, 8 + 4 * k, at)
        struct.pack_into("<7I", out, at, len(pos), mesh, len(vi), len(ni), table, plist, nlist)
    return bytes(out)


def pose_tables(cat):
    """DOA2U pose block ('apa'): per table ([(key, shape)], {shape: [in-betweens]})."""
    p = 0x14
    while u32(cat, p) and u32(cat, p + 4) != 6:
        p += 8
    b = 0x14 + u32(cat, p)
    if not u32(cat, p) or cat[b:b + 3] != b"apa":
        raise ValueError("no pose block")
    out = []
    for t in range(u32(cat, b + 4)):
        n, ptr, n2, ptr2, _last = struct.unpack_from("<5I", cat, 0x14 + u32(cat, b + 8 + 4 * t))
        keys = [(cat[0x14 + ptr + 2 * i], cat[0x14 + ptr + 2 * i + 1]) for i in range(n)]
        chains = {}
        entries = [struct.unpack_from("<II", cat, 0x14 + ptr2 + 8 * j) for j in range(n2)]
        entries.sort(key=lambda e: e[0] != 0)
        for _src, r in entries:
            r += 0x14
            while r + 4 <= len(cat) and cat[r] != 0xFF:
                dst, count = cat[r], cat[r + 1]
                chains.setdefault(dst, list(cat[r + 2:r + 2 + min(count, 2)]))
                r += 4
        out.append((keys, chains))
    return out


def grid_fits(rows, columns, flags):
    """Whether a DOA2U kind-2 cloth grid fits FUN_0004cad0's node table.

    In DOA2.xbe cloth_grid_init (0x4cad0), byte +5 (rows/strands) passes
    unclamped for <= 0x1c (28) and byte +6 (columns/links) for <= 0x18 (24);
    the scratch arrays in FUN_00051110 and cloth_grid_skin_nodes (0x50a50)
    are sized for 28x24 (0x1c0 / 0x2a00 bytes), and each row allocates
    (columns + 1) nodes (28 * 25 = 700 max).
    """
    if rows <= 0 or columns <= 0 or rows > 28 or columns > 24:
        return False
    return rows * (columns + 1) <= 700 or (flags & 0xFFFF) == 0


def physics_pool_bytes(cat):
    """Per-fighter physics work pool use (bytes) of a DOA2U CAT (limit 0xc800)."""
    base = u32(cat, 8)
    total, q = 0, base
    while u32(cat, q) != 0xFF:
        kind, off = u32(cat, q), u32(cat, q + 4)
        q += 8
        rec = base + off
        if kind == 1:
            total += cat[rec] * 0x40
        elif kind == 2:
            rows = cat[rec + 5] if cat[rec + 5] <= 0x1C else 0x1B
            cols = cat[rec + 6] if cat[rec + 6] <= 0x18 else 0x17
            total += rows * 0x1C + cols * 4 + rows * (cols + 1) * 0x40
        elif kind in (9, 0xC):
            total += 0x300
    return total


def check_physics_limits(cat):
    """Verify per-fighter physics capacities enforced by DOA2.xbe FUN_000587f0."""
    base = u32(cat, 8)
    q, kinds, groups, last = base, [], 0, None
    while u32(cat, q) != 0xFF:
        kind, off = u32(cat, q), u32(cat, q + 4)
        rec = base + off
        if kind == 1 and cat[rec] > MAX_CHAIN_LINKS:
            raise ValueError(f"physics chain has {cat[rec]} links (limit {MAX_CHAIN_LINKS})")
        if kind == 2 and not grid_fits(cat[rec + 5], cat[rec + 6], u32(cat, rec + 8)):
            raise ValueError(f"physics grid {cat[rec + 5]}x{cat[rec + 6]} exceeds table")
        if kind == 0xFE and last != 0xFE:
            groups += 1
        kinds.append(kind)
        last = kind
        q += 8
    checks = (
        (kinds.count(1), 80, "kind-1 chains"),
        (kinds.count(2), 8, "kind-2 grids"),
        (kinds.count(3), 16, "kind-3 accessories"),
        (kinds.count(0), 3, "kind-0 groups"),
        (kinds.count(0xFA), 8, "0xFA low-detail copies"),
        (kinds.count(0xFB), 4, "0xFB records"),
        (groups, 16, "0xFE groups"),
    )
    for got, limit, label in checks:
        if got > limit:
            raise ValueError(f"{label} count {got} exceeds limit {limit}")
    used = physics_pool_bytes(cat)
    if used > PHYSICS_POOL_LIMIT:
        raise ValueError(f"physics pool {used} exceeds limit {PHYSICS_POOL_LIMIT}")
    return used


# ---- Obfuscated DOA3 pack .cat header recovery ------------------------------

_VALID_DOA3_PHYS = frozenset(range(12)) | frozenset(range(249, 255))


def doa3_section_a_tags(cat, a, end):
    """Scan DOA3 section A header words for tag 3 (materials) and tag 4 offsets, plus raw words."""
    words, p = [], a + 12
    while p < end and u32(cat, p) != 0:
        words.append(u32(cat, p))
        p += 4
    mat_off = next(
        (words[i + 1] for i, w in enumerate(words)
         if w == 3 and i + 1 < len(words) and 0x14 <= words[i + 1] < end - a),
        None,
    )
    tag4_off = next(
        (words[i + 1] for i, w in enumerate(words)
         if w == 4 and i + 1 < len(words) and 0x14 <= words[i + 1] < end - a),
        None,
    )
    return words, mat_off, tag4_off


def _doa3_section_b(cat, c):
    a = 0x14
    _words, mat_off, tag4_off = doa3_section_a_tags(cat, a, c)
    if tag4_off is not None:
        start = (a + tag4_off + 15) & ~15
    else:
        if mat_off is not None:
            q = a + mat_off
        else:
            q = a + u32(cat, a + 8)
            while q < c and cat[q] != 0xFF:
                q += 1
            q = (q + 4) & ~3
        while q < c and cat[q] != 0xFF:
            q += 0x4C
        start = (q + 0x4C + 15) & ~15
    cand = start
    while cand < c:
        q, n = cand, 0
        failed_at = None
        while q + 8 <= c and u32(cat, q) != 0xFF:
            k, o = u32(cat, q), u32(cat, q + 4)
            if k not in _VALID_DOA3_PHYS or (o != 0xFFFFFFFF and (o < 8 or o >= c - cand)):
                failed_at = q
                break
            q += 8
            n += 1
        if failed_at is not None:
            # Every cand' in (cand, failed_at] (step 16) visits failed_at with an
            # equal or tighter (c - cand') bound and fails at the same record.
            cand = start + ((failed_at + 8 - start + 15) // 16) * 16
            continue
        if q + 4 <= c and u32(cat, q) == 0xFF:
            if n > 0 or cand == start:
                return cand
            cand = start + ((q + 4 - start + 15) // 16) * 16
            continue
        break
    return start


def _doa3_section_d(cat, after):
    found = None
    for p in range(after, len(cat) - 8, 4):
        v = u32(cat, p)
        if not 8 <= v <= 0x100 or v % 4 or p + v > len(cat) or u32(cat, p + v - 4) != 0:
            continue
        offs = [u32(cat, p + 4 * i) for i in range(v // 4 - 1)]
        if offs != sorted(offs) or offs[0] != v or p + offs[-1] + 12 > len(cat):
            continue
        if all(
            cat[p + o + 8] < 128 and cat[p + o + 9] < 32 and cat[p + o + 10] < 32
            and p + u32(cat, p + o + 4) + 96 <= len(cat) and p + u32(cat, p + o) < len(cat)
            for o in offs
        ):
            found = p
    return found


def plain_doa3_cat(cat):
    """Recover a plain 5-word header on a DOA3 .cat whose header words were scrambled."""
    if len(cat) < 0x20:
        raise ValueError("DOA3 .cat file is too short")
    if u32(cat, 0) == 1:
        return bytes(cat)
    # Standard DOA3 XOR-keyed header (loadfile.afs): seed in word 0, key = seed >> 5.
    seed, *raw_offs = struct.unpack_from("<5I", cat, 0)
    key = seed >> 5
    decoded = []
    for o in raw_offs:
        decoded.append(o ^ key)
        key = key * 5 // 7
    if (decoded[0] == 0x14 and 0x14 < decoded[1] < decoded[2] < decoded[3] < len(cat)
            and cat[decoded[2]:decoded[2] + 3] == b"LNK"):
        return struct.pack("<5I", 1, *decoded) + bytes(cat[0x14:])
    # Fallback for mod-pack files with obfuscated headers over a plain body.
    c = cat.find(b"LNK\x000100")
    if c < 0:
        raise ValueError("cannot find LNK section in DOA3 .cat")
    b = _doa3_section_b(cat, c)
    d = _doa3_section_d(cat, c)
    if d is None or not (0x14 < b < c < d < len(cat)):
        raise ValueError("cannot rebuild DOA3 .cat header")
    return struct.pack("<5I", 1, 0x14, b, c, d) + bytes(cat[0x14:])


# ---- Mods folder layout helpers ---------------------------------------------

def _iter_active_costume_files(mods_dir, suffix, ignore_mods=(), ignore_rel_by_mod=None):
    """Yield (mod_name_lower, char_id, stem_lower, path) for active `*{suffix}` files under `mods_dir`."""
    mods_dir = Path(mods_dir)
    suffix_low = suffix.lower()
    ignored = {m.lower() for m in ignore_mods}
    ignored_rels = {
        m.lower(): {Path(r).as_posix().lower() for r in rels}
        for m, rels in (ignore_rel_by_mod or {}).items()
    }
    if not mods_dir.is_dir():
        return
    for mod in sorted(mods_dir.iterdir()):
        mod_low = mod.name.lower()
        if not mod.is_dir() or mod.name.startswith((".", "_")) or mod_low in ignored:
            continue
        costume_dirs = [d for d in sorted(mod.iterdir()) if d.is_dir() and d.name.lower() == "costumes"]
        if not costume_dirs:
            continue
        skip_rels = ignored_rels.get(mod_low, ())
        for costumes in costume_dirs:
            for p in sorted(costumes.rglob("*")):
                if not p.is_file() or p.suffix.lower() != suffix_low:
                    continue
                rel_no_ext = p.relative_to(mod).with_suffix("").as_posix().lower()
                if rel_no_ext in skip_rels:
                    continue
                try:
                    char_id = int(p.parent.name)
                except ValueError:
                    continue
                yield mod_low, char_id, p.stem.lower(), p


def occupied_slots_in(mods_dir, ignore_mods=(), ignore_rel_by_mod=None):
    """Per fighter character ID -> set of occupied primary slot numbers under `mods_dir`."""
    occupied = {}
    for _mod, char_id, stem, _p in _iter_active_costume_files(mods_dir, ".xpr", ignore_mods, ignore_rel_by_mod):
        if stem.startswith(("s", "r")):
            continue
        try:
            slot = int(stem.split("_", 1)[0].split("h", 1)[0])
        except ValueError:
            continue
        if slot >= 0:
            occupied.setdefault(char_id, set()).add(slot)
    return occupied


_STANDALONE_EXTRA_RE = re.compile(r"^([0-9]{2}|[1-9][0-9]{2})(?:_([1-7]))?(?:h([1-3]))?$")
_STOCK_EXTRA_RE = re.compile(r"^s([0-9]{2})_([0-7])(?:h([1-3]))?$")


def is_canonical_primary_stem(stem):
    """True when `stem` is a canonical runtime primary slot (`00`..`99`, then `100`..`159`)."""
    return stem.isascii() and stem.isdigit() and int(stem) < MAX_EXTRA_SLOTS and stem == f"{int(stem):02d}"


def is_discoverable_extra_stem(stem):
    """True when `stem` matches a non-rNN extra costume key extra_costumes.c can load."""
    m = _STANDALONE_EXTRA_RE.fullmatch(stem)
    if m is not None:
        return int(m.group(1)) < MAX_EXTRA_SLOTS
    m = _STOCK_EXTRA_RE.fullmatch(stem)
    if m is not None:
        return int(m.group(1)) < 24
    return False


def doa4_listed_stems(costumes_dir):
    """What import_doa4_costumes.py wrote in a mod's costumes folder, as costumes/<fighter>/<stem>; None without its manifest."""
    try:
        stems = json.loads((Path(costumes_dir) / DOA4_MANIFEST).read_text(encoding="utf-8"))["stems"]
        return {str(stem).lower() for stem in stems.values()}
    except FileNotFoundError:
        return None
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return set()


def _rel_stem(path):
    return path.relative_to(path.parents[2]).with_suffix("").as_posix().lower()


def _is_doa4_hair(path):
    """True for an extra hairstyle import_doa4_costumes.py added, not a player's own in the same folder."""
    return path.stem[-2:-1].lower() == "h" and _rel_stem(path) in (doa4_listed_stems(path.parents[1]) or ())


def _is_own_in_doa4_mod(path):
    """True for a player's own file in a folder import_doa4_costumes.py made."""
    listed = doa4_listed_stems(path.parents[1])
    return listed is not None and _rel_stem(path) not in listed


def active_costume_pairs_in(mods_dir, ignore_mods=(), ignore_rel_by_mod=None):
    """Per fighter character ID -> set of complete runtime-discoverable extra stems across active mods.

    Leaves out DOA4 hairstyles and a player's own after one: the game gives them only the slots no costume needs.
    """
    found = {".xpr": {}, ".cat": {}}
    counted = {}
    for suffix, by_char in found.items():
        for _mod, char_id, stem, path in _iter_active_costume_files(mods_dir, suffix, ignore_mods, ignore_rel_by_mod):
            if is_discoverable_extra_stem(stem):
                by_char.setdefault(char_id, set()).add(stem)
                if not _is_doa4_hair(path):  # also where another mod has either file: its may be the one that loads
                    counted.setdefault(char_id, set()).add(stem)
    pairs = {}
    for char_id, xprs in found[".xpr"].items():
        complete = xprs & found[".cat"].get(char_id, set())
        needed = complete & counted.get(char_id, set())
        needed -= {stem for stem in needed if stem[-2:-1] == "h" and
                   any(f"{stem[:-1]}{style}" in complete - needed for style in range(1, int(stem[-1])))}
        if needed:
            pairs[char_id] = needed
    return pairs


def active_costume_keys_in(mods_dir, ignore_mods=(), ignore_rel_by_mod=None, suffixes=(".xpr", ".cat")):
    """Set of `(char_id, stem)` keys present with any of `suffixes` across active mods."""
    keys = set()
    for suffix in suffixes:
        for _mod, char_id, stem, _p in _iter_active_costume_files(mods_dir, suffix, ignore_mods, ignore_rel_by_mod):
            keys.add((char_id, stem))
    return keys


def extra_pair_counts_in(mods_dir, ignore_mods=(), ignore_rel_by_mod=None):
    """Per fighter character ID -> count of complete runtime-discoverable extra pairs across active mods."""
    return {c: len(stems) for c, stems in active_costume_pairs_in(mods_dir, ignore_mods, ignore_rel_by_mod).items()}


def next_slots_in(mods_dir, ignore_mods=(), ignore_rel_by_mod=None):
    """Map fighters with occupied slots to one past their highest primary slot."""
    occupied = occupied_slots_in(mods_dir, ignore_mods, ignore_rel_by_mod)
    return {c: max(slots) + 1 for c, slots in occupied.items() if slots}


def allocate_primary_slot(next_slots, occupied_slots, char_id):
    """Pick a primary slot for `char_id`, appending first and falling back to gaps."""
    used = occupied_slots.setdefault(char_id, set())
    slot = next_slots.get(char_id, 0)
    while slot < MAX_EXTRA_SLOTS and slot in used:
        slot += 1
    if slot >= MAX_EXTRA_SLOTS:
        slot = next((s for s in range(MAX_EXTRA_SLOTS) if s not in used), None)
        if slot is None:
            return None
    used.add(slot)
    if slot >= next_slots.get(char_id, 0):
        next_slots[char_id] = slot + 1
    return slot


def find_mod_primary_slots(mods_dir):
    """Map active mod folder name (lower) -> (character_id, slot) for single-row mods."""
    cats = {
        (mod_low, char_id, stem)
        for mod_low, char_id, stem, _p in _iter_active_costume_files(mods_dir, ".cat")
        if is_canonical_primary_stem(stem)
    }
    found = {}
    for mod_low, char_id, stem, path in _iter_active_costume_files(mods_dir, ".xpr"):
        if mod_low in found or not is_canonical_primary_stem(stem) or _is_own_in_doa4_mod(path):
            continue
        if (mod_low, char_id, stem) in cats:
            found[mod_low] = (char_id, int(stem))
    return found


def find_mod_stock_slots(mods_dir):
    """Map active mod folder name (lower) -> (character_id, stock_group, col) for stock-variant mods."""
    cats = set()
    for mod_low, char_id, stem, _p in _iter_active_costume_files(mods_dir, ".cat"):
        match = _STOCK_EXTRA_RE.fullmatch(stem)
        if match is not None and match.group(3) is None and int(match.group(1)) < 24:
            cats.add((mod_low, char_id, stem))
    found = {}
    for mod_low, char_id, stem, path in _iter_active_costume_files(mods_dir, ".xpr"):
        if mod_low in found or _is_own_in_doa4_mod(path):
            continue
        match = _STOCK_EXTRA_RE.fullmatch(stem)
        if match is not None and match.group(3) is None and int(match.group(1)) < 24:
            if (mod_low, char_id, stem) in cats:
                found[mod_low] = (char_id, int(match.group(1)), int(match.group(2)))
    return found


def safe_mod_dir(out_dir, mod_name):
    """Return `out_dir / mod_name`, rejecting empty, hidden/disabled ('.'/'_'), or traversal names."""
    if not mod_name or mod_name.startswith((".", "_")) or any(ch in mod_name for ch in ("/", "\\", ":", "\0")):
        raise ValueError(
            f"invalid mod folder name {mod_name!r} (choose a discoverable name not starting with '.' or '_')"
        )
    root = Path(out_dir).resolve()
    target = (root / mod_name).resolve()
    if target.parent != root or target.name != mod_name:
        raise ValueError(f"mod folder {mod_name!r} escapes {out_dir}")
    return Path(out_dir) / mod_name


def write_if_changed(path, data):
    """Write `data` to `path` only when missing or different."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)


def _prune_empty_parents(directory, stop_at):
    """Remove empty directories upward until reaching `stop_at` (not removed)."""
    stop = Path(stop_at).resolve()
    cur = Path(directory)
    while cur.exists():
        if cur.resolve() == stop:
            break
        try:
            cur.rmdir()
        except OSError:
            break
        cur = cur.parent


def publish_mod_files(out_dir, mod_name, files, *, remove_paths=(), receipt=None):
    """Atomically write `files` ({rel_path: bytes}) into `out_dir/mod_name` and remove `remove_paths`.

    Unrelated files inside `out_dir/mod_name` are preserved. New files are staged in a
    sibling temporary directory first; if any write, swap, or KeyboardInterrupt occurs,
    every backed-up file is restored. Any backup that cannot be restored is kept on disk
    and its path is reported on stderr. An optional (name, bytes) receipt in
    out_dir participates in the same rollback. Use None for its data to remove it.
    """
    out_dir = Path(out_dir)
    mod_dir = safe_mod_dir(out_dir, mod_name)
    out_dir.mkdir(parents=True, exist_ok=True)
    stage_dir = Path(tempfile.mkdtemp(prefix=f".staging-{mod_name}-", dir=out_dir))
    backup_dir = Path(tempfile.mkdtemp(prefix=f".backup-{mod_name}-", dir=out_dir))
    staged = []
    committed = False
    keep_backup = False
    created_mod_dir = not mod_dir.exists()
    mod_root = mod_dir.resolve()

    def _validate_live_rel(rel_path):
        rel_path = Path(rel_path)
        if rel_path.is_absolute() or ".." in rel_path.parts:
            raise ValueError(f"invalid relative path {rel_path}")
        # resolve() can keep Windows' long-path prefix while another worker creates a parent folder.
        parent_resolved = Path(str((mod_dir / rel_path).parent.resolve()).removeprefix("\\\\?\\"))
        try:
            parent_resolved.relative_to(mod_root)
        except ValueError as err:
            raise ValueError(f"path {rel_path} resolves outside {mod_dir}") from err
        return rel_path

    try:
        live_root = mod_dir
        writes = {_validate_live_rel(r): data for r, data in files.items()}
        removals = [_validate_live_rel(r) for r in remove_paths]
        if receipt is not None:
            name, data = receipt
            if not re.fullmatch(r"\.[a-z0-9_-]+\.json", name):
                raise ValueError(f"invalid receipt name {name!r}")
            live_root = out_dir
            writes = {Path(mod_name) / rel: data for rel, data in writes.items()}
            removals = [Path(mod_name) / rel for rel in removals]
            if data is None:
                removals.append(Path(name))
            else:
                writes[Path(name)] = data
        to_backup = list(dict.fromkeys([*writes, *removals]))
        for rel, data in writes.items():
            src = stage_dir / rel
            write_if_changed(src, data)
            staged.append((rel, src))

        for rel in to_backup:
            live = live_root / rel
            if os.path.lexists(live) and (live.is_symlink() or not live.is_dir()):
                bak = backup_dir / rel
                bak.parent.mkdir(parents=True, exist_ok=True)
                os.replace(live, bak)

        for rel, src in staged:
            live = live_root / rel
            live.parent.mkdir(parents=True, exist_ok=True)
            os.replace(src, live)

        committed = True
        for rel in remove_paths:
            _prune_empty_parents((mod_dir / rel).parent, stop_at=out_dir)
    except BaseException:
        if not committed:
            keep_backup = True
            unlink_failed = {}
            for rel, src in reversed(staged):
                live = live_root / rel
                if not os.path.lexists(src) and os.path.lexists(live):
                    try:
                        live.unlink()
                    except OSError as unlink_err:
                        unlink_failed[rel] = (live, unlink_err)
            restore_failed = False
            restored_rels = set()
            for root_p, _dirs, filenames in os.walk(backup_dir, topdown=False):
                for fname in filenames:
                    bak = Path(root_p) / fname
                    if not (bak.is_symlink() or bak.is_file()):
                        continue
                    rel = bak.relative_to(backup_dir)
                    live = live_root / rel
                    try:
                        live.parent.mkdir(parents=True, exist_ok=True)
                        os.replace(bak, live)
                        restored_rels.add(rel)
                    except OSError as restore_err:
                        restore_failed = True
                        print(
                            f"Warning: could not restore {live} ({restore_err}); backup kept at {backup_dir}",
                            file=sys.stderr,
                        )
            for rel, (live, unlink_err) in unlink_failed.items():
                if rel not in restored_rels:
                    print(
                        f"Warning: rollback could not remove newly installed {live} ({unlink_err})",
                        file=sys.stderr,
                    )
            keep_backup = restore_failed
            if created_mod_dir and not keep_backup and mod_dir.is_dir():
                shutil.rmtree(mod_dir, ignore_errors=True)
        raise
    finally:
        shutil.rmtree(stage_dir, ignore_errors=True)
        if not keep_backup:
            shutil.rmtree(backup_dir, ignore_errors=True)
