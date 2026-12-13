# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 3 fighter's move bank (BIN) and motions (MOT) to DOA2U's.

DOA2U's fighters are DOA3's with the engine's move rows renumbered, the common
reactions and the command byte-code renumbered, the hold table halved and one
table narrowed. What the renumbering cannot say (sound ids, reactions DOA2U
dropped) is learned from the fighters both games have. tools/import_christie.py
feeds it; the addresses are DOA2U's code that reads each table.
"""
from collections import Counter, defaultdict
import difflib
import math
import struct

BIN_LIMIT = 0x18000                     # 0xd8500: the bank's BIN region
MOT_LIMIT = 0x440000 - 0x200000 - 0x18000 - 0xc0000   # and its main MOT region
SECTIONS = 33                           # 0xd3440 copies 0x21 header offsets


def u16(b, x): return struct.unpack_from("<H", b, x)[0]
def u32(b, x): return struct.unpack_from("<I", b, x)[0]
def put16(b, x, v): struct.pack_into("<H", b, x, v)


def need(ok, what):
    if not ok:
        raise ValueError(what)


# ---- move rows (section 0) ---------------------------------------------------
# DOA3 rows 48-53, 204-207, 216-217 and 222-223 are DOA3-only engine moves and
# DOA2U inserts one row at 55, in every fighter both games have.
DROPPED = set(range(48, 54)) | set(range(204, 208)) | {216, 217, 222, 223}
INSERTED = 55
COMMON_ROWS = 211                       # DOA2U rows below this are the engine's


def move(i):
    """A DOA3 move row's DOA2U row; None if DOA2U has no such row."""
    if i >= 0x2000 or i == 0xffff:
        return i
    if i in DROPPED:
        return None
    return i - sum(1 for k in DROPPED if k < i) + (i >= 61)


def unmove(j):
    return next(i for i in range(j + 20) if move(i) == j) if j != INSERTED else None


# ---- reactions ---------------------------------------------------------------
# DOA2U: ids 0..0x1d are the fighter's own section 8, 0x1e..0x284 the common
# table 0x6afbe0, and from 0x285 the attacker's section 8 from row 0x1e
# (0x109910). DOA3 stores 0x4000 | id and its common table has 0x293 records.
T2, N2, N3 = 0x6afbe0, 0x267, 0x293
NEW_ROWS = (0x237, 0x236)               # DOA3 common records DOA2U moved into section 8
# DOA3 common reactions whose motions DOA2U dropped have no DOA2U id. First
# choice: what DOA2U's Hitomi has for the same id in the same hit-table field;
# else these, her most frequent choices.
SUBSTITUTE = {0x88: 0x1, 0x8a: 0x1, 0x16a: 0x14c, 0x1d5: 0x1b5, 0x22f: 0x1e, 0x230: 0x192,
              0x231: 0x1b4, 0x232: 0x1c6, 0x233: 0x18c, 0x234: 0x18c, 0x235: 0x18c}


def reaction_map(x2, table3):
    """{DOA3 common reaction id: DOA2U id} and DOA3's records."""
    r2 = [x2[T2 + 16 * i:T2 + 16 * i + 16] for i in range(N2)]
    r3 = [table3[16 * i:16 * i + 16] for i in range(N3)]
    out = {}
    for tag, a0, a1, b0, _ in difflib.SequenceMatcher(None, r3, r2, autojunk=False).get_opcodes():
        if tag == "equal":
            out.update({0x1e + a0 + k: 0x1e + b0 + k for k in range(a1 - a0)})
    for i in range(N3):                 # records only moved: the nearest identical one
        hits = [0x1e + k for k in range(N2) if r2[k] == r3[i]]
        if 0x1e + i not in out and hits:
            out[0x1e + i] = min(hits, key=lambda h: abs(h - 0x1e - i))
    return out, r3


# ---- launches ----------------------------------------------------------------
# A reaction record's byte 12 picks the launch it throws the victim on (0xff:
# none): a 12-byte row {s32 angle, f32 speed, u8 drag row} (0xf35d0, 0xf4be0).
# DOA2U has 0x92 rows at 0x69dd08; DOA3 has the same rows and more after them,
# so a DOA3 row past DOA2U's last reads what follows the table.
LAUNCHES2, LAUNCH_ROWS2, LAUNCH_ROW = 0x69dd08, 0x92, 12


def launch_map(rows2, rows3):
    """{DOA3 launch row: DOA2U row}: the same row, else one DOA2U holds
    elsewhere, else the closest launch velocity with the same drag row."""
    def split(table):
        return [table[x:x + LAUNCH_ROW] for x in range(0, len(table) - LAUNCH_ROW + 1, LAUNCH_ROW)]

    def velocity(row):
        angle, speed, drag = struct.unpack_from("<ifB", row)
        turn = angle * math.tau / 0x10000
        return speed * math.cos(turn), speed * math.sin(turn), drag

    r2, r3 = split(rows2), split(rows3)
    out = {}
    for i, row in enumerate(r3):
        if i < len(r2) and r2[i] == row:
            out[i] = i
        elif row in r2:
            out[i] = r2.index(row)
        else:
            x, y, drag = velocity(row)
            out[i] = min((j for j in range(len(r2)) if velocity(r2[j])[2] == drag),
                         key=lambda j: math.hypot(velocity(r2[j])[0] - x, velocity(r2[j])[1] - y))
    return out


def learn_substitutes(known, b3, b2):
    """{(DOA3 id, hit-table field): DOA2U id} from Hitomi's two banks."""
    h3, h2 = header(b3), header(b2)
    seen = defaultdict(Counter)
    for r in range((section_end(h2, 2, len(b2)) - h2[2]) // 0x24):
        for k in range(12):
            x, y = u16(b3, h3[2] + 0x24 * r + 2 * k) & 0x3fff, u16(b2, h2[2] + 0x24 * r + 2 * k)
            if 0x1e <= x < 0x1e + N3 and x not in known and x not in NEW_ROWS and y < 0x285:
                seen[(x, k)][y] += 1
    return {key: c.most_common(1)[0][0] for key, c in seen.items()}


# ---- command byte-code (read backwards, 0x1cc90) -----------------------------
ARGS = {0: 1, 1: 1, 2: 1, 3: 1, 4: 1, 5: 1, 6: 1, 7: 2, 8: 2, 9: 1, 0xa: 1, 0xb: 1, 0xc: 1, 0xd: 2,
        0xe: 2, 0xf: 1, 0x10: 2, 0x11: 2, 0x12: 2, 0x13: 2, 0x14: 2, 0x15: 0, 0x16: 0, 0x17: 0,
        0x18: 0, 0x19: 0, 0x1a: 0, 0x1b: 2, 0x1c: 0, 0x1d: 3, 0x1e: 0, 0x20: 0, 0x21: 0, 0x22: 0,
        0x23: 2, 0x24: 1, 0x25: 1, 0x26: 0, 0x27: 0, 0x28: 0, 0x29: 0, 0x2a: 0, 0x2b: 3,
        **{k: 1 for k in range(0x2c, 0x33)}}
ACCEPT2, ACCEPT3 = 0x1f, 0x22   # a record's last op in each game
NOP2, FAIL2 = 0x1c, 0x15       # the default case; on to the next record
OPS = {**{k: k for k in range(0xe)}, 0xf: 0xf, 0x12: 0x10, 0x13: 0x11, 0x14: 0x12, 0x15: 0x13,
       0x17: 0x14, **{k: k - 3 for k in range(0x18, 0x29)}, 0x2b: 0x26, 0x2c: 0x27, 0x2d: 0x28,
       0x2e: 0x29, 0x2f: 0x2a, 0x30: 0x2b, **{k: k - 6 for k in range(0x32, 0x39)}}
DOA3_ONLY = {0xe: 2, 0x10: 1, 0x11: 1, 0x16: 2, 0x29: 0, 0x2a: 0, 0x31: 1, 0x39: 0}
ARGS3 = {**{k: ARGS[v] for k, v in OPS.items() if v in ARGS}, **DOA3_ONLY}
OWN_MOVE_OPS = {*range(0x10, 0x14), 0x23}          # DOA2U numbering, u16 move at op - 2
OPP_MOVE_OPS = {0x14}                              # the opponent's move at op - 2
# DOA3 character id -> DOA2U's, by the two games' name tables.
CHARS = {**{k: k for k in range(10)}, 11: 11, 12: 12, 13: 13, 14: 21, 17: 17, 19: 19, 20: 20, 24: 24}


def walk(b, p, accept, args):
    """Positions of the ops of the command record whose first op is at p."""
    ops = []
    while b[p] != accept:
        ops.append(p)
        p -= 1 + args[b[p]]
    return ops, p


# ---- motion scripts (section 21, 0xdd590) ------------------------------------
def opcode_lengths(x2):
    out, a = {}, 0x69db80             # (op, argument words) pairs ended by 0xfffe; 0xf1f80
    while u16(x2, a) != 0xfffe:
        out[u16(x2, a)] = u16(x2, a + 2)
        a += 4
    return out


def scripts(b, h, lengths):
    """{offset: [(position, op, arguments)]} for every script in section 21."""
    out = {}
    for t in {u32(b, h[21] + 4 * i) for i in range(1024)}:
        ops, p = [], t
        while u16(b, p) != 0xffff:
            op = u16(b, p)
            n = 0 if op in (0x6666, 0x7777) else lengths.get(op, 0)
            ops.append((p, op, [u16(b, p + 2 + 2 * k) for k in range(n)]))
            p += 2 + 2 * n
        out[t] = ops
    return out


# Her own sounds are DOA3's bank 0x1f (voice_go.wva). DOA2U gave 0x1f to Hitomi
# and no fighter 0x18, which game_sfx_id_category (0xfbaf0) still counts as a
# fighter's voice; recomp-runtime/christie.c loads her bank as 0x18.
OWN_BANK3, OWN_BANK = 0x1f, 0x18
# Her intro, win and loss lines are DOA3 voice cues 0x8280 on, entries of its
# voice.afs; DOA2U's own lines end at 0x82e9, so hers play as 0x8300 on, from
# her own voice.afs (recomp-runtime/christie.c).
VOICE3, VOICE, VOICES = 0x8280, 0x8300, 29


def sound_map(shared, lengths):
    """DOA3 -> DOA2U sound ids of script op 3 (0xdd290), from scripts both games kept."""
    seen = defaultdict(Counter)
    for b3, b2 in shared:
        h3, h2 = header(b3), header(b2)
        s3, s2 = scripts(b3, h3, lengths), scripts(b2, h2, lengths)
        for i in range(1024):
            x, y = s3[u32(b3, h3[21] + 4 * i)], s2[u32(b2, h2[21] + 4 * i)]
            if [o for _, o, _ in x] == [o for _, o, _ in y]:
                for (_, o, a), (_, _, c) in zip(x, y):
                    if o == 3:
                        seen[a[0]][c[0]] += 1
    return {k: v.most_common(1)[0][0] for k, v in seen.items()}


# ---- BIN ---------------------------------------------------------------------
def header(b):
    return [u32(b, 4 * i) for i in range(SECTIONS)]


def section_end(h, i, size):
    return min([x for x in h if x > h[i]] + [size])


def rows(b, h, i, size):
    end = section_end(h, i, len(b))
    return [bytes(b[x:x + size]) for x in range(h[i], end - size + 1, size)]


class Tables:
    """What the conversion reads from both executables and the fighters both games have.

    x2: DOA2U's executable as loaded. table3: DOA3's common reaction records.
    shared: [(DOA3 BIN, DOA2U BIN)] of the shared fighters; hitomi: hers in that list.
    launches3: DOA3's launch rows."""

    def __init__(self, x2, table3, shared, hitomi, launches3):
        self.x2 = x2
        self.reactions, self.records3 = reaction_map(x2, table3)
        self.launch_rows = launch_map(x2[LAUNCHES2:LAUNCHES2 + LAUNCH_ROW * LAUNCH_ROWS2], launches3)
        self.launches3 = launches3
        self.lengths = opcode_lengths(x2)
        self.donor3, self.donor2 = shared[hitomi]
        self.sounds = sound_map(shared, self.lengths)
        self.learned = learn_substitutes(self.reactions, self.donor3, self.donor2)
        self.notes = Counter()

    def launch(self, record):
        """A DOA3 reaction record with its launch renumbered."""
        row = record[12]
        if row == 0xff:
            return record
        need(row in self.launch_rows, f"launch row {row:#x} is past DOA3's table")
        new = self.launch_rows[row]
        if self.launches3[LAUNCH_ROW * row:LAUNCH_ROW * row + LAUNCH_ROW] != \
                self.x2[LAUNCHES2 + LAUNCH_ROW * new:LAUNCHES2 + LAUNCH_ROW * new + LAUNCH_ROW]:
            self.notes["launches substituted"] += 1
        return record[:12] + bytes([new]) + record[13:]

    def reaction(self, v, rows8, field=None):
        """DOA3 0x4000 | id -> DOA2U id. rows8: the fighter's section 8 rows."""
        if v == 0xffff:
            return v
        need(v & 0x4000, f"reaction {v:#x} is not a DOA3 id")
        x = v & 0x3fff
        if x < 0x1e:
            return x
        if x >= 0x1e + N3:
            return x - (N3 - N2)
        if x in NEW_ROWS:
            return 0x267 + rows8 + NEW_ROWS.index(x)
        if x in self.reactions:
            return self.reactions[x]
        self.notes["reactions substituted"] += 1
        return self.learned.get((x, field), SUBSTITUTE.get(x, 0x1e))


def convert_bin(src, tables):
    src = bytes(src)
    out = bytearray(src)
    h = header(src)
    # Christie's header has 33 offsets, older fighters 34; DOA2U reads 33.
    need(h[0] in (4 * SECTIONS, 4 * SECTIONS + 4) and h[22] == 0, "not a DOA3 fighter bank")
    d3, d2 = tables.donor3, tables.donor2
    hd3, hd2 = [u32(d3, 4 * i) for i in range(34)], [u32(d2, 4 * i) for i in range(34)]

    # Sections 0 (8-byte moves, the last row their end) and 20 (12-byte frames).
    def remap_rows(sec, size, terminator):
        old = rows(src, h, sec, size)
        dold, dnew = rows(d3, hd3, sec, size), rows(d2, hd2, sec, size)
        body = old[:-1] if terminator else old
        count = move(len(body) - 1) + 1
        new = []
        for j in range(count):
            i = unmove(j)
            if i is None:                               # DOA2U's inserted row: Hitomi's
                new.append(dnew[j])
            elif j < COMMON_ROWS and old[i] == dold[i]:  # an engine row: DOA2U's version
                new.append(dnew[j])
            else:
                new.append(old[i])
        return b"".join(new + ([old[-1]] if terminator else [])), count

    sec0, moves = remap_rows(0, 8, True)
    sec20, frames = remap_rows(20, 12, False)
    need(frames == moves, "move and frame rows differ")

    # Section 8 (16-byte motion records, ended by a row whose second byte is 0xff) gains the two
    # records DOA2U moved out of the common table.
    rec8 = rows(src, h, 8, 16)
    d8o, d8n = rows(d3, hd3, 8, 16), rows(d2, hd2, 8, 16)
    rec8 = [d8n[i] if i < len(d8o) and rec8[i] == d8o[i] and i < len(d8n) else tables.launch(rec8[i])
            for i in range(len(rec8))]
    extra = bytearray(tables.launch(tables.records3[0x237 - 0x1e]))
    extra[2] = 0x07
    rec8 += [bytes(extra), tables.launch(tables.records3[0x236 - 0x1e])]
    rows8 = len(rec8) - 2
    sec8 = b"".join(rec8) + b"\x00\xff\x00\x00"

    def own(v, where):
        if v >= 0xff00:                             # none, or section 32's negative markers
            return v
        r = move(v)
        need(r is not None and r < moves, f"{where}: move {v:#x} has no DOA2U row")
        return r

    # Section 2: hit slots, 12 reaction ids at +0 (0x10afa0), 0x24 bytes each.
    for x in range(h[2], section_end(h, 2, len(src)) - 0x23, 0x24):
        for k in range(12):
            put16(out, x + 2 * k, tables.reaction(u16(src, x + 2 * k), rows8, k))
    # Section 3: hold catch rows, 6 moves per hit slot. DOA2U reads row = slot
    # (0x109d80); DOA3 holds every row twice, so DOA2U row k is DOA3 row 2k.
    end3 = section_end(h, 3, len(src))
    hold = [src[x:x + 12] for x in range(h[3], end3 - 11, 12)]
    need(len(hold) % 2 == 0 and all(hold[k] == hold[k + 1] for k in range(0, len(hold), 2)),
         "hold rows are not doubled")
    sec3 = b"".join(struct.pack("<6H", *[own(v, "section 3") for v in struct.unpack("<6H", r)])
                    for r in hold[::2])
    out[h[3]:end3] = sec3.ljust(end3 - h[3], b"\xff")
    # Section 4: throws, 0x20 bytes: moves at +0x18 and +0x1a, section 5 row at +0x1c.
    throw_rows = 0
    for x in range(h[4], section_end(h, 4, len(src)) - 0x1f, 0x20):
        put16(out, x + 0x18, own(u16(src, x + 0x18), "section 4"))
        put16(out, x + 0x1a, own(u16(src, x + 0x1a), "section 4"))
        throw_rows = max(throw_rows, src[x + 0x1c] + 1)
    # Section 5: the victim's reactions, 8 ids per throw row (0x1119b0).
    for x in range(h[5], h[5] + 16 * throw_rows, 2):
        put16(out, x, tables.reaction(u16(src, x), rows8))
    # Section 30: the CPU's move pairs (0x16320 op 0x25).
    for x in range(h[30], section_end(h, 30, len(src)), 2):
        put16(out, x, own(u16(src, x), "section 30"))
    # Section 32: per hit slot, move columns then 3 words. DOA3 has 16 columns,
    # DOA2U 14 (0x10a450 reads 14 at a 0x11-word stride).
    end32 = section_end(h, 32, len(src))
    count = (end32 - h[32]) // 38
    sec32 = bytearray()
    for r in range(count):
        row = [u16(src, h[32] + 38 * r + 2 * k) for k in range(19)]
        need(row[14] == row[15] == 0xffff, "section 32 uses a column DOA2U lacks")
        sec32 += struct.pack("<17H", *[own(v, "section 32") for v in row[:14]], *row[16:])
    sec32 += src[h[32] + 38 * count:end32]          # the list after the rows, as it is
    out[h[32]:end32] = sec32.ljust(end32 - h[32], bytes(1))
    # Section 4 rows point (u32 at +4) into that list, which moved up 4 bytes a row.
    for x in range(h[4], section_end(h, 4, len(src)) - 0x1f, 0x20):
        p = u32(src, x + 4)
        if h[32] <= p < end32:
            need(p >= h[32] + 38 * count, "section 4 points into section 32's rows")
            struct.pack_into("<I", out, x + 4, p - 4 * count)

    # Commands: section 1 lists zero-ended groups of record pointers.
    groups, p = [], h[1]
    while u32(src, p):
        groups.append(u32(src, p))
        p += 4
    starts = set()
    for g in set(groups):
        while u32(src, g):
            starts.add(u32(src, g))
            g += 4
    done = set()
    for p in sorted(starts):
        ops, acc = walk(src, p, ACCEPT3, ARGS3)
        put16(out, acc - 2, own(u16(src, acc - 2), "command"))
        out[acc] = ACCEPT2
        for q in ops:
            if q in done:
                continue
            done.add(q)
            op3 = src[q]
            if op3 in DOA3_ONLY:
                # 0x10, an input test, is gone from DOA2U Hitomi's records: no-ops.
                # The other DOA3-only tests have no DOA2U equivalent: the record
                # fails rather than firing without its test.
                out[q - DOA3_ONLY[op3]:q + 1] = bytes([NOP2] * (DOA3_ONLY[op3] + 1))
                if op3 != 0x10:
                    out[q] = FAIL2
                    tables.notes["commands disabled"] += 1
                continue
            op = out[q] = OPS[op3]
            if op in OWN_MOVE_OPS:
                put16(out, q - 2, own(u16(src, q - 2), "command"))
            elif op in OPP_MOVE_OPS:
                v = u16(src, q - 2)
                put16(out, q - 2, move(v) if v < 224 else v)
            elif op == 0x2b:                            # the opponent's id and move
                put16(out, q - 3, move(u16(src, q - 3)) if u16(src, q - 3) < 224 else u16(src, q - 3))
                out[q - 1] = CHARS.get(src[q - 1], src[q - 1])

    # Motion scripts: op 3 plays a sound (0xdd290); ids DOA2U lacks become skip words.
    for ops in scripts(src, h, tables.lengths).values():
        for q, op, a in ops:
            if op == 3:
                if a[0] >> 8 == OWN_BANK3:
                    put16(out, q + 2, OWN_BANK << 8 | a[0] & 0xff)
                elif VOICE3 <= a[0] < VOICE3 + VOICES:
                    put16(out, q + 2, VOICE + a[0] - VOICE3)
                elif a[0] in tables.sounds:
                    put16(out, q + 2, tables.sounds[a[0]])
                else:
                    put16(out, q, 0x6666)
                    put16(out, q + 2, 0x6666)
                    tables.notes["sound cues removed"] += 1

    # The rebuilt sections go at the end; nothing else points into the old ones.
    for i, data in ((0, sec0), (20, sec20), (8, sec8)):
        while len(out) % 16:
            out.append(0)
        struct.pack_into("<I", out, 4 * i, len(out))
        out += data
    need(len(out) <= BIN_LIMIT, f"the BIN is {len(out):#x} bytes; the game has room for {BIN_LIMIT:#x}")
    return bytes(out)


# ---- MOT ---------------------------------------------------------------------
def mot_parts(m):
    """The index (a record offset per motion) and every block's size."""
    index = []
    while u32(m, 4 * len(index)):
        index.append(u32(m, 4 * len(index)))
    pointers = set(index)
    for r in set(index):
        pointers |= {u32(m, r + 4 * k) for k in range(44)} - {0}
    ordered = sorted(pointers) + [len(m)]
    size = {p: ordered[i + 1] - p for i, p in enumerate(ordered[:-1])}
    return index, size


def convert_mot(m, drop):
    """The main MOT without the motions in drop. Both games read the same
    records (0xd3490); DOA3's file is larger than DOA2U's region."""
    m = bytes(m)
    index, size = mot_parts(m)
    need(all(r % 4 == 0 and r + 176 <= len(m) for r in index), "not a motion file")
    default = Counter(index).most_common(1)[0][0]
    index = [default if i in drop else r for i, r in enumerate(index)]
    out = bytearray(4 * len(index) + 4)         # the index and its zero end
    moved = {}

    def place(p):
        if p not in moved:
            while len(out) % 4:
                out.append(0)
            moved[p] = len(out)
            out.extend(m[p:p + size[p]])
        return moved[p]

    for r in dict.fromkeys(index):
        new = place(r)
        for k in range(44):
            c = u32(m, r + 4 * k)
            struct.pack_into("<I", out, new + 4 * k, place(c) if c else 0)
    for i, r in enumerate(index):
        struct.pack_into("<I", out, 4 * i, moved[r])
    need(len(out) <= MOT_LIMIT, f"the main MOT is {len(out):,} bytes; the game has room for {MOT_LIMIT:,}")
    return bytes(out)


# ---- throw links (DOA3 0xad790; DOA2U fighter_hold_link_apply 0x1091b0) -------
# 20-byte rows {u8 character, 0, u16 move, u16 next move, ...}: a throw that
# catches becomes the next move (the victim plays next + 1), some only near a
# wall. DOA2U's table (0x440f60) is DOA3's with the moves renumbered and
# without Christie's rows.
LINK_ROW = 20


def throw_links(table3, character):
    """A character's rows of DOA3's throw-link table, in DOA2U's numbering."""
    out = bytearray()
    for x in range(0, len(table3), LINK_ROW):
        row = bytearray(table3[x:x + LINK_ROW])
        if row[0] == character:
            for field in (2, 4):
                put16(row, field, move(u16(row, field)))
            out += row
    return bytes(out)


# ---- knock-back rows (DOA2U fighter_move_collision_record 0x10b0e0) ----------
# 16-byte rows {u16 move, 0, f32 distance, f32, u8 kind, u8 flag, 0, 0}, ended
# by a move of 0xffff, a list per character at 0x6ab908: a move listed there
# knocks the victim back into the stage, through a window or over an edge.
# DOA2U retuned every fighter's list and gave Christie an empty one.
COLLISION_ROW = 16


def collision_rows(rows3):
    """DOA3 knock-back rows, without their end row, in DOA2U's numbering;
    moves DOA2U dropped lose theirs."""
    out = bytearray()
    for x in range(0, len(rows3), COLLISION_ROW):
        row, r = bytearray(rows3[x:x + COLLISION_ROW]), move(u16(rows3, x))
        if r is not None:
            put16(row, 0, r)
            out += row
    return bytes(out)


def played_motions(bin2):
    """Motions of the fighter's own MOT that a converted BIN plays."""
    h = header(bin2)
    refs = {u16(bin2, x) for x in range(h[0], section_end(h, 0, len(bin2)), 8)}
    refs |= {u16(bin2, x) for x in range(h[8], section_end(h, 8, len(bin2)), 16)}
    return {r for r in refs if r < 0x2000}


def stored_motions(mots2):
    """Motion numbers that any of DOA2U's main MOTs holds."""
    ids = set()
    for m in mots2:
        index, _ = mot_parts(m)
        default = Counter(index).most_common(1)[0][0]
        ids |= {i for i, r in enumerate(index) if r != default}
    return ids


def convert(tables, bin3, mot3, mots2):
    """A DOA3 fighter's BIN and main MOT -> DOA2U's. mots2: DOA2U's main MOTs.
    Only motions no DOA2U fighter has and the BIN never plays are dropped."""
    bin2 = convert_bin(bin3, tables)
    keep = stored_motions(mots2) | played_motions(bin2)
    index, _ = mot_parts(mot3)
    default = Counter(index).most_common(1)[0][0]
    drop = {i for i, r in enumerate(index) if r != default and i not in keep}
    return bin2, convert_mot(mot3, drop)
