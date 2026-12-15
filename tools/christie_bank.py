# SPDX-License-Identifier: GPL-3.0-or-later
"""Convert a Dead or Alive 3 fighter's move bank (BIN) and motions (MOT) to DOA2U's.

DOA2U's fighters are DOA3's with the engine's move rows renumbered, the common
reactions and the command byte-code renumbered, the hold table halved and one
table narrowed. What the renumbering cannot say (sound ids) is learned from the
fighters both games have; common reactions DOA2U dropped become the fighter's
own, with their motions added to a copy of DOA2U's common motions.
tools/import_christie.py feeds it; the addresses are DOA2U's code that reads
each table.
"""
from collections import Counter, defaultdict
import difflib
import re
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
# A move row's byte 2 picks the move it ends in from a table (DOA2U 0x6b23a0,
# DOA3 Japan 0x2cbfd0: u16 kind, u16 move; fighter_command_to_motion, 0x10eff0)
# whose entries past 0xb9 serve each game's own fighters. Her 236KK's second kick
# ends in 0xe5 (DOA3 0xf2), DOA2U's entry 0x2d. DOA2U has none for her 4P+K
# charge's end in its strike (entry 0xd0): christie.c gives it.
END_ENTRIES = {0xbd: 0x2d}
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
# Common records DOA2U dropped with their motions (0x88, 0x168, 0x22f-0x235...)
# have no DOA2U id: the ones a fighter's hit slots use follow those two.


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
    for i in range(N3):                 # end-table entries past 0xb9 diverged (DOA3 0x1d5's 0xc9 -> DOA2U 0x1b5's 0x9a)
        if 0x1e + i not in out and len(r3[i]) == 16 and r3[i][2] >= 0xba:
            hits = [0x1e + k for k in range(N2) if r2[k][:2] == r3[i][:2] and r2[k][3:] == r3[i][3:]]
            if len(hits) == 1:
                out[0x1e + i] = hits[0]
    return out, r3


# ---- launches ----------------------------------------------------------------
# A reaction record's byte 12 picks the launch it throws the victim on (0xff:
# none): a 12-byte row {s32 angle, f32 speed, u8 drag row} (0xf35d0, 0xf4be0).
# DOA2U has 0x92 rows at 0x69dd08; DOA3 has the same rows and more after them,
# so a DOA3 row past DOA2U's last reads what follows the table.
LAUNCHES2, LAUNCH_ROWS2, LAUNCH_ROW = 0x69dd08, 0x92, 12


# 0xd6..0xd9 are a transient extension in christie.c, scoped to the three
# launch readers. Allocate only rows the converted bank actually references.
EXTRA_LAUNCH = 0xd6


def launch_map(rows2, rows3):
    """Keep exact matches only, preferring the original index."""
    stock = [rows2[i:i + LAUNCH_ROW] for i in range(0, len(rows2), LAUNCH_ROW)]
    out = {}
    for i in range(0, len(rows3), LAUNCH_ROW):
        row = rows3[i:i + LAUNCH_ROW]
        if row in stock:
            out[i // LAUNCH_ROW] = i // LAUNCH_ROW if rows2[i:i + LAUNCH_ROW] == row else stock.index(row)
    return out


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
# DOA3's op 0x16 tests the move before the current one, which DOA2U still keeps
# (0x7caa2c) but no op reads: it becomes op 0x13 (0x1a5b0, which no fighter's
# records use) with this bit on its move, and christie.c answers it.
PREVIOUS_MOVE_OP3, PREVIOUS_MOVE_OP, PREVIOUS_MOVE = 0x16, 0x13, 0x8000
MID_HOLDS = (0x6f, 0x70)                           # DOA2U's mid punch and mid kick holds
HELD, BACK, FORWARD = 0x09, 0x80, 0x40             # op 0x09 tests a held direction
# DOA3 character id -> DOA2U's, by the two games' name tables.
CHARS = {**{k: k for k in range(10)}, 11: 11, 12: 12, 13: 13, 14: 21, 17: 17, 19: 19, 20: 20, 24: 24}


def walk(b, p, accept, args):
    """Positions of the ops of the command record whose first op is at p."""
    ops = []
    while b[p] != accept:
        ops.append(p)
        p -= 1 + args[b[p]]
    return ops, p


def drop_command_records(out, groups, starts, moves):
    """Remove command records targeting any move in `moves` from every group."""
    dropped = {p for p in starts if u16(out, walk(out, p, ACCEPT2, ARGS)[1] - 2) in moves}
    for g in sorted(set(groups)):
        members = []
        while u32(out, g + 4 * len(members)):
            members.append(u32(out, g + 4 * len(members)))
        kept = [m for m in members if m not in dropped]
        if len(kept) != len(members):
            struct.pack_into(f"<{len(kept) + 1}I", out, g, *kept, 0)
    return len(dropped)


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
                    if o == 3 and (a[0] >= 0x1000 or c[0] < 0x1000):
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
        self.extra_launches = bytearray()
        self.lengths = opcode_lengths(x2)
        self.donor3, self.donor2 = shared[hitomi]
        self.sounds = sound_map(shared, self.lengths)
        self.notes = Counter()

    def launch(self, record):
        """A DOA3 reaction record with its launch renumbered."""
        row = record[12]
        if row == 0xff:
            return record
        if row not in self.launch_rows:
            data = self.launches3[row * LAUNCH_ROW:(row + 1) * LAUNCH_ROW]
            need(len(data) == LAUNCH_ROW and data[8] < 5, f"invalid launch row {row:#x}")
            need(len(self.extra_launches) < 4 * LAUNCH_ROW, "too many extra launches")
            self.launch_rows[row] = EXTRA_LAUNCH + len(self.extra_launches) // LAUNCH_ROW
            self.extra_launches += data
        new = self.launch_rows[row]
        return record[:12] + bytes([new]) + record[13:]

    def reaction(self, v, added):
        """DOA3 0x4000 | id -> DOA2U id. added: {DOA3 common id: DOA2U id} of the
        common records the fighter's section 8 holds."""
        if v == 0xffff:
            return v
        need(v & 0x4000, f"reaction {v:#x} is not a DOA3 id")
        x = v & 0x3fff
        if x < 0x1e:
            return x
        if x >= 0x1e + N3:
            return x - (N3 - N2)
        if x in added:
            return added[x]
        need(x in self.reactions, f"reaction {x:#x} has no DOA2U record")
        return self.reactions[x]


def scale_hold_damage(out, h, hold_damage):
    """Patch section 7 (hold) damage byte lists in place for DOA2U damage parity.

    hold_damage maps a sec7 row index to a tuple of byte values of the same
    length as the existing 0xff-terminated list. Refuses aliased dmg_off
    pointers or length mismatches so section offsets stay valid."""
    offs = []
    p = h[7]
    while p + 24 <= len(out):
        off = u32(out, p + 8)
        if off == 0xffffffff:
            break
        offs.append(off)
        p += 24
    need(p + 24 <= len(out), "unterminated section 7")
    counts = Counter(offs)
    patched = 0
    for row, values in sorted(hold_damage.items()):
        need(0 <= row < len(offs), f"hold damage row {row} is out of range")
        off = offs[row]
        need(counts[off] == 1, f"hold damage row {row} shares dmg_off {off:#x}")
        end = out.find(b"\xff", off)
        need(end != -1, f"unterminated hold damage list at {off:#x}")
        need(len(values) == end - off,
             f"hold damage row {row} expects {end - off} byte(s), got {len(values)}")
        need(all(0 <= v < 0xff for v in values), f"hold damage row {row} out of range: {values}")
        out[off:end] = bytes(values)
        patched += 1
    return patched


def patch_6fk(out, h, lengths, hit1_slot=0x59):
    """Tune Christie's 6F+K (Ren-Ken-Kyaku, motion 0xed):
    1. Drop op 0x28(0xb4) and change op 0x45(0xb4, 0xa) -> (0x0, 0xa) so
       logical and ending yaw stay front-facing (christie.c's pose_sample
       spins the airborne landing pose 180 deg to match).
    2. Replace Hit 1's front standing reactions (0x80/0x84 side stumble) with
       0x40 (in-place critical stun) so Hit 2 connects consistently with stock
       hitboxes on both kicks."""
    mot = 0xed
    script_off = u32(out, h[21] + 4 * mot)
    ops = scripts(out, h, lengths)[script_off]
    # Replace Hit 1's front standing normal/CH stumble (0x80/0x84) with 0x40 in-place stun.
    slot_off = h[2] + 0x24 * hit1_slot
    need(u16(out, slot_off) == 0x80 and u16(out, slot_off + 6) == 0x84,
         f"unexpected 6F+K Hit 1 reactions: {u16(out, slot_off):#x}, {u16(out, slot_off + 6):#x}")
    put16(out, slot_off, 0x40)
    put16(out, slot_off + 6, 0x40)
    dropped_turn = turned = False
    for q, op, a in ops:
        if op == 0x28 and a[0] == 0xb4 and not dropped_turn:
            put16(out, q, 0x6666)
            put16(out, q + 2, 0x6666)
            dropped_turn = True
        elif op == 0x45 and a[0] == 0xb4:
            put16(out, q + 2, 0)
            turned = True
    need(dropped_turn and turned, "unexpected 6F+K (mot 0xed) script layout")


def convert_bin(src, tables, drop_commands=(), hold_damage=None, tune_6fk=False):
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
    sec0 = bytearray(sec0)
    for x in range(8 * COMMON_ROWS + 2, 8 * moves, 8):
        sec0[x] = END_ENTRIES.get(sec0[x], sec0[x])
    sec20, frames = remap_rows(20, 12, False)
    need(frames == moves, "move and frame rows differ")

    # Section 8 (16-byte motion records, ended by a row whose second byte is 0xff) gains the two
    # records DOA2U moved out of the common table, then the dropped ones the hit slots use.
    rec8 = rows(src, h, 8, 16)
    d8o, d8n = rows(d3, hd3, 8, 16), rows(d2, hd2, 8, 16)
    rec8 = [d8n[i] if i < len(d8o) and rec8[i] == d8o[i] and i < len(d8n) else tables.launch(rec8[i])
            for i in range(len(rec8))]
    slots = range(h[2], section_end(h, 2, len(src)) - 0x23, 0x24)
    dropped = sorted({x for s in slots for k in range(12) if 0x1e <= (x := u16(src, s + 2 * k) & 0x3fff) < 0x1e + N3
                      and x not in tables.reactions and x not in NEW_ROWS})
    extra = bytearray(tables.launch(tables.records3[0x237 - 0x1e]))
    extra[2] = 0x07
    added = {x: 0x285 + len(rec8) - 0x1e + i for i, x in enumerate(NEW_ROWS + tuple(dropped))}
    rec8 += [bytes(extra)] + [tables.launch(tables.records3[x - 0x1e]) for x in NEW_ROWS[1:] + tuple(dropped)]
    tables.notes["reactions added"] += len(dropped)
    sec8 = b"".join(rec8) + b"\x00\xff\x00\x00"

    def own(v, where):
        if v >= 0xff00:                             # none, or section 32's negative markers
            return v
        r = move(v)
        need(r is not None and r < moves, f"{where}: move {v:#x} has no DOA2U row")
        return r

    # Section 2: hit slots, 12 reaction ids at +0 (0x10afa0), 0x24 bytes each,
    # and at +0x1c the move an attack that hit goes on to (0x1097e0).
    for x in slots:
        for k in range(12):
            put16(out, x + 2 * k, tables.reaction(u16(src, x + 2 * k), added))
        put16(out, x + 0x1c, own(u16(src, x + 0x1c), "section 2"))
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
        put16(out, x, tables.reaction(u16(src, x), added))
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
            if op3 == PREVIOUS_MOVE_OP3:
                out[q] = PREVIOUS_MOVE_OP
                put16(out, q - 2, own(u16(src, q - 2), "command") | PREVIOUS_MOVE)
                continue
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

    if drop_commands:
        tables.notes["commands disabled"] += drop_command_records(out, groups, starts, drop_commands)

    # DOA3 folds its two mid holds together (0xaf580): her 4F also catches mid
    # kicks. DOA2U does not (0x109d80) and gives every fighter a 6F for the kick
    # hold (0x70, section 3 row 6), so each group with her 4F gets a 6F like it.
    punch = [p for p in starts if u16(out, walk(out, p, ACCEPT2, ARGS)[1] - 2) == MID_HOLDS[0]]
    need(len(punch) == 1, "not one 4F hold record")
    ops, acc = walk(out, punch[0], ACCEPT2, ARGS)
    back = [q for q in ops if out[q] == HELD and out[q - 1] == BACK]
    need(len(back) == 1, "the 4F record holds no single back")
    record = bytearray(out[acc - 2:punch[0] + 1])
    put16(record, 0, MID_HOLDS[1])
    record[back[0] - 1 - (acc - 2)] = FORWARD
    kick = len(out) + len(record) - 1               # a record pointer names its last byte
    out += record
    for g in sorted(set(groups)):
        members = []
        while u32(out, g + 4 * len(members)):
            members.append(u32(out, g + 4 * len(members)))
        if punch[0] in members:
            while len(out) % 4:
                out.append(0)
            at = len(out)
            out += struct.pack(f"<{len(members) + 2}I", *members, kick, 0)
            for i, v in enumerate(groups):
                if v == g:
                    struct.pack_into("<I", out, h[1] + 4 * i, at)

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

    if hold_damage:
        tables.notes["hold damage rows scaled"] += scale_hold_damage(out, h, hold_damage)

    if tune_6fk:
        patch_6fk(out, h, tables.lengths, hit1_slot=u16(sec0, 8 * 0x127 + 4) & 0xff)

    # The rebuilt sections go at the end; nothing else points into the old ones.
    for i, data in ((0, sec0), (20, sec20), (8, sec8)):
        while len(out) % 16:
            out.append(0)
        struct.pack_into("<I", out, 4 * i, len(out))
        out += data
    need(len(out) <= BIN_LIMIT, f"the BIN is {len(out):#x} bytes; the game has room for {BIN_LIMIT:#x}")
    return bytes(out)


# ---- MOT ---------------------------------------------------------------------
def mot_parts(m, endian="<"):
    """The index (a record offset per motion) and every block's size."""
    word = endian + "I"
    index = []
    while struct.unpack_from(word, m, 4 * len(index))[0]:
        index.append(struct.unpack_from(word, m, 4 * len(index))[0])
    pointers = set(index)
    for r in set(index):
        pointers |= {struct.unpack_from(word, m, r + 4 * k)[0] for k in range(44)} - {0}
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


# ---- Continue screen subtitles (DOA3 0x30b058 / 0x30ba68, entry 0x2f) --------
# Six language pointers {JP (cp932), EN, FR, DE, IT, ES (cp1252)} packed as
# 6 u32 byte offsets followed by NUL-terminated UTF-16LE strings for DOA2U's
# subtitle drawer (0xbaac0, table 0x6903c8).
CONTINUE_LANGS = 6


def subtitle_texts(image3, row_ptr):
    """NUL-terminated UTF-16LE for JP, EN, FR, DE, IT and ES, including spacing codes."""
    for lang in range(CONTINUE_LANGS):
        p = u32(image3, row_ptr + 4 * lang)
        end = image3.find(b"\0", p)
        need(p != 0 and end != -1, f"bad subtitle pointer for language {lang}")
        text = image3[p:end].decode("cp932" if lang == 0 else "cp1252")
        yield text.encode("utf-16le") + b"\0\0"


def continue_subtitles(image3, row_ptr):
    out = bytearray(4 * CONTINUE_LANGS)
    for lang, text in enumerate(subtitle_texts(image3, row_ptr)):
        struct.pack_into("<I", out, 4 * lang, len(out))
        out += text
    return bytes(out)


def pose_subtitles(image3, continue_row, character):
    """Nine Christie rows and one Helena tag row per list, then the alternate Continue."""
    # DOA3 0x58fc0 / 0x59690: both pointer tables move with the Continue rows.
    delta = continue_row - 0x30b4c0
    rows = []
    for table, tag in ((0x30afd8, 1), (0x30c7e8, 0)):
        p = u32(image3, table + delta + 4 * character)
        for i in range(9):
            action = move(u16(image3, p + 24))
            need(action is not None and action != 0xffff, "bad Christie subtitle move")
            rows.append((p, action))
            p += 28
        need(u16(image3, p + 24) == 0xffff, "unexpected Christie subtitle count")
        p = u32(image3, table + delta + 4 * 7)
        while u16(image3, p + 24) != HELENA_TAG[tag][0]:
            need(u16(image3, p + 24) != 0xffff, "missing Helena tag subtitle")
            p += 28
        rows.append((p, HELENA_FIRST + tag))
    rows.append((continue_row + 24, VOICE + 0x1a))
    out = bytearray(28 * len(rows))
    for i, (p, action) in enumerate(rows):
        for lang, text in enumerate(subtitle_texts(image3, p)):
            struct.pack_into("<I", out, i * 28 + lang * 4, len(out))
            out += text
        struct.pack_into("<HH", out, i * 28 + 24, action, 1)
    return bytes(out)


# ---- throw cameras (DOA2U g_character_move_camera_lists 0x637908) ------------
# DOA3's rows are 16 bytes {u16 state, u16 move, f32 dist, u16 mode, u16 script,
# u16 frames, u16 flags}; DOA2U inserts {s16 stage1, s16 stage2} (-1, -1) at +8.
# Camera scripts and channel streams share the same format with renumbered ops:
# DOA3 script ops 0x09/0x0b/0x0c/0x0e/0x0f -> DOA2U 0x0a/0x0c/0x0d/0x13/0x14;
# DOA3 stream ops 0x09/0x0a -> DOA2U 0x08/0x09.
THROW_CAMERA_ROW3 = 16
SCRIPT_OPS = {0x00: 0x00, 0x04: 0x04, 0x05: 0x05, 0x09: 0x0a, 0x0b: 0x0c, 0x0c: 0x0d, 0x0e: 0x13, 0x0f: 0x14}
STREAM_OPS = {0x01: 0x01, 0x02: 0x02, 0x03: 0x03, 0x05: 0x05, 0x09: 0x08, 0x0a: 0x09}


def _camera_ops(image, addr, end_op):
    """Read {u16 op, u16 words, ...} records from a DOA3 camera script or stream."""
    out, x = [], addr
    while x + 4 <= len(image):
        op, words = struct.unpack_from("<2H", image, x)
        need(words > 0 and x + 4 * words <= len(image), f"truncated camera op {op:#x} at {x:#x}")
        out.append((op, words, list(struct.unpack_from(f"<{words}I", image, x))))
        x += 4 * words
        if op == end_op:
            return out
    raise ValueError(f"unterminated camera script or stream at {addr:#x}")


def throw_cameras(image3, rows3, cam_tables):
    """Her throw_cameras.bin: header {u32 rows, u32 scripts, u32 streams[4]},
    DOA2U 20-byte move-camera rows (script ids 0-based), script and stream byte
    offsets into the payload, then the translated DOA2U scripts and streams."""
    need(len(rows3) % THROW_CAMERA_ROW3 == 0, "throw camera rows are truncated")
    scripts_ptr, *stream_ptrs = cam_tables
    script_ids, script_order = {}, []
    stream_ids, stream_order = [{} for _ in range(4)], [[] for _ in range(4)]

    def add_script(sid):
        if sid not in script_ids:
            script_ids[sid] = len(script_order)
            script_order.append(sid)
        return script_ids[sid]

    def add_stream(ch, sid):
        need(0 <= ch < 4, f"bad camera stream channel {ch}")
        if sid not in stream_ids[ch]:
            stream_ids[ch][sid] = len(stream_order[ch])
            stream_order[ch].append(sid)
        return stream_ids[ch][sid]

    rows_out = []
    for x in range(0, len(rows3), THROW_CAMERA_ROW3):
        st, mv3, dist, mode, scr, frames, flags = struct.unpack_from("<HHfHHHH", rows3, x)
        mv2 = move(mv3)
        if mv2 is None:
            continue
        local_scr = add_script(scr) if mode == 3 else scr
        rows_out.append((st, mv2, dist, mode, local_scr, frames, flags))

    translated_scripts = []
    i = 0
    while i < len(script_order):
        addr = u32(image3, scripts_ptr + 4 * script_order[i])
        out = bytearray()
        for op, words, raw in _camera_ops(image3, addr, 0x0f):
            need(op in SCRIPT_OPS, f"unknown DOA3 camera script op {op:#x}")
            raw[0] = SCRIPT_OPS[op] | (words << 16)
            if op == 0x0b:
                need(words == 3, "bad alt-script op size")
                raw[2] = add_script(raw[2])
            elif op == 0x0c:
                need(words == 3, "bad stream-link op size")
                raw[2] = add_stream(raw[1], raw[2])
            out += struct.pack(f"<{words}I", *raw)
        translated_scripts.append(bytes(out))
        i += 1

    translated_streams = []
    for ch in range(4):
        ch_streams = []
        for sid in stream_order[ch]:
            addr = u32(image3, stream_ptrs[ch] + 4 * sid)
            out = bytearray()
            for op, words, raw in _camera_ops(image3, addr, 0x0a):
                need(op in STREAM_OPS, f"unknown DOA3 camera stream op {op:#x}")
                raw[0] = STREAM_OPS[op] | (words << 16)
                out += struct.pack(f"<{words}I", *raw)
            ch_streams.append(bytes(out))
        translated_streams.append(ch_streams)

    row_bytes = b"".join(struct.pack("<HHfhhHHHH", st, mv, dist, -1, -1, mode, scr, frames, flags)
                         for st, mv, dist, mode, scr, frames, flags in rows_out)
    offsets, payload = [], bytearray()
    for blob in translated_scripts + [b for ch in translated_streams for b in ch]:
        offsets.append(len(payload))
        payload += blob
    head = struct.pack("<6I", len(rows_out), len(translated_scripts), *(len(ch) for ch in translated_streams))
    return head + row_bytes + struct.pack(f"<{len(offsets)}I", *offsets) + bytes(payload)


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


# ---- common motions and scripts (anime_cm.bin id 1, comon.mot id 2: 0xd35c0) -
COMMON_LIMIT = 0x140000                 # christie.c's buffer for it; 0xd8500 allocates 0x130000
COMMON_SCRIPTS_LIMIT = 0xa000           # 0xd8500 allocates 0xa000 for anime_cm.bin


def common_scripts(bin2, scr2, scr3):
    """DOA2U's common move scripts (anime_cm.bin) with DOA3's scripts for the
    common reactions section 8 plays that DOA2U dropped (pointed at its empty
    0xffff script)."""
    wanted = {u16(r, 0) & 0x1fff for r in rows(bin2, header(bin2), 8, 16) if 0x2000 <= u16(r, 0) < 0x4000}
    off2, off3 = u32(scr2, 0), u32(scr3, 0)
    out = bytearray(scr2)
    for n in sorted(wanted):
        need(n < 0x400, f"common script {n:#x} is out of range")
        p2, p3 = u32(scr2, off2 + 4 * n), u32(scr3, off3 + 4 * n)
        if u16(scr2, p2) != 0xffff or u16(scr3, p3) == 0xffff:
            continue
        q = p3
        while q + 2 <= len(scr3) and u16(scr3, q) != 0xffff:
            q += 2
        need(q + 2 <= len(scr3), f"unterminated DOA3 common script {n:#x}")
        if len(out) & 1:
            out.append(0)
        struct.pack_into("<I", out, off2 + 4 * n, len(out))
        out.extend(scr3[p3:q + 2])
    need(len(out) <= COMMON_SCRIPTS_LIMIT,
         f"the common scripts are {len(out):,} bytes; the buffer has {COMMON_SCRIPTS_LIMIT:,}")
    return bytes(out)


def common_motions(bin2, com2, com3):
    """DOA2U's common motions with DOA3's that the converted BIN's section 8
    plays and DOA2U dropped, at their numbers. The relocation walks the index
    and skips a record it has moved, so the added ones can go at the end."""
    wanted = {u16(r, 0) & 0x1fff for r in rows(bin2, header(bin2), 8, 16) if 0x2000 <= u16(r, 0) < 0x4000}
    (index2, _), (index3, size3) = mot_parts(com2), mot_parts(com3)
    default2, default3 = (Counter(index).most_common(1)[0][0] for index in (index2, index3))
    out = bytearray(com2)
    placed = {}

    def place(p):
        if p not in placed:
            while len(out) % 4:
                out.append(0)
            placed[p] = len(out)
            out.extend(com3[p:p + size3[p]])
        return placed[p]

    for n in sorted(wanted):
        if index2[n] != default2 or index3[n] == default3:
            continue                                # DOA2U has it, or neither game does
        record = place(index3[n])
        for k in range(44):
            c = u32(com3, index3[n] + 4 * k)
            struct.pack_into("<I", out, record + 4 * k, place(c) if c else 0)
        struct.pack_into("<I", out, 4 * n, record)
    need(len(out) <= COMMON_LIMIT, f"the common motions are {len(out):,} bytes; the buffer has {COMMON_LIMIT:,}")
    return bytes(out)


def convert(tables, bin3, mot3, mots2, drop_commands=(), hold_damage=None, tune_6fk=False):
    """A DOA3 fighter's BIN and main MOT -> DOA2U's. mots2: DOA2U's main MOTs.
    Only motions no DOA2U fighter has and the BIN never plays are dropped."""
    bin2 = convert_bin(
        bin3, tables, drop_commands=drop_commands, hold_damage=hold_damage, tune_6fk=tune_6fk)
    keep = stored_motions(mots2) | played_motions(bin2)
    index, _ = mot_parts(mot3)
    default = Counter(index).most_common(1)[0][0]
    drop = {i for i, r in enumerate(index) if r != default and i not in keep}
    return bin2, convert_mot(mot3, drop)


# ---- DOA4 slope throws (optional --doa4 backport) ----------------------------
# DOA3 has no slope throws for Christie, so near a drop she does her normal 5T.
# DOA4 gives her a 4-phase ride-down and sheer-drop slope throw in gokei.bin
# (big-endian, 34 sections; move rows 0x233..0x23a and 0x23d..0x23e) and
# gokei.mot (the same 44-channel Hermite format, big-endian). DOA2U's engine
# already runs 4-phase rows in g_ledge_throw_table (0x4417f0, 28 bytes each:
# {ch, trig=0x7f, mv, fall, land, fup, probe, place, side, flag=0}).
DOA4_SECTIONS = 34
DOA4_SLOPE_MOVES = (0x233, 0x234, 0x235, 0x236, 0x237, 0x238, 0x239, 0x23a, 0x23d, 0x23e)
DOA4_KNOCKDOWN_MOVES = {0x23a, 0x23e}  # land_V and fup_V end in DOA2U 0x07 (knocked down)
DOA4_STRIP_OPS = {0x91: 1, 0x89: 2}
DOA4_SOUNDS = {
    0x0004: 0x001f, 0x0008: 0x003f, 0x0034: 0x001e,
    0x0065: 0x0017, 0x00ad: 0x0007, 0x00b5: 0x001c,
    0x100d: 0x1801, 0x1010: 0x1807, 0x1011: 0x1800,
    0x1029: 0x1805, 0x102a: 0x1805, 0x1038: 0x1809,
}
EDGE_ROW = 28
# (probe, place, side) for e1 (drop behind thrower) and e2 (drop behind victim),
# matched to her 0x1ef / 0x1ed / 0x1f2 root-Z travel against DOA2U's 4-phase rows.
DOA4_EDGE_GEOMETRY = ((-1.5, 1.75, 1.50), (3.0, 2.80, 1.50))


def doa4_slope_throws(bin2, mot2, bin4, mot4, lengths, character=20):
    """Append Christie's DOA4 4-phase slope throws to her converted BIN and MOT,
    and return (bin2, mot2, edges.bin). Runs after christie_ai.convert_ai."""
    h4 = [struct.unpack_from(">I", bin4, 4 * i)[0] for i in range(DOA4_SECTIONS)]
    need(h4[0] == 4 * DOA4_SECTIONS, "not a DOA4 fighter bank")
    h2 = header(bin2)

    end0 = section_end(h2, 0, len(bin2))
    while end0 >= h2[0] + 8 and not any(bin2[end0 - 8:end0]):
        end0 -= 8
    base_moves = (end0 - h2[0]) // 8 - 1
    need(base_moves > 0, "empty section 0")
    sec0_body = bin2[h2[0]:h2[0] + 8 * base_moves]
    sec0_term = bin2[h2[0] + 8 * base_moves:h2[0] + 8 * base_moves + 8]
    sec20_body = bin2[h2[20]:h2[20] + 12 * base_moves]

    p6 = h2[6]
    while p6 + 24 <= len(bin2) and u32(bin2, p6 + 8) != 0xffffffff:
        p6 += 24
    need(p6 + 24 <= len(bin2), "unterminated section 6")
    s6_base = (p6 - h2[6]) // 24
    sec6_existing = bin2[h2[6]:p6]
    sec6_term = bin2[p6:p6 + 24]

    out = bytearray(bin2)
    s6_map, s6_order = {}, []
    slope_rows = []
    for mv4 in DOA4_SLOPE_MOVES:
        end_byte = 0x07 if mv4 in DOA4_KNOCKDOWN_MOVES else 0x00
        mot_id, _nxt, cls, s6_4, _pad = struct.unpack_from(">HHBBI", bin4, h4[0] + 10 * mv4)
        if s6_4 not in s6_map:
            s6_map[s6_4] = s6_base + len(s6_order)
            s6_order.append(s6_4)
        r20 = struct.unpack_from(">6H", bin4, h4[20] + 16 * mv4)
        slope_rows.append((mot_id, end_byte, cls, s6_map[s6_4], r20))

    # Rebuild section 6 at the end with the 5 new throw damage rows and their 0xff-ended lists.
    while len(out) % 16:
        out.append(0)
    sec6_at = len(out)
    table_bytes = len(sec6_existing) + 24 * len(s6_order) + 24
    dmg_blob = bytearray()
    sec6_added = bytearray()
    for s6_4 in s6_order:
        f0, b4, dmg_off, b12, f16, u20 = struct.unpack_from(">f4sI4sfI", bin4, h4[6] + 24 * s6_4)
        dmg_end = bin4.find(b"\xff", dmg_off)
        need(dmg_end != -1, f"unterminated DOA4 damage list at {dmg_off:#x}")
        dmg_at = sec6_at + table_bytes + len(dmg_blob)
        dmg_blob += bin4[dmg_off:dmg_end + 1]
        sec6_added += struct.pack("<f4sI4sfI", f0, b4, dmg_at, b12, f16, u20)
    struct.pack_into("<I", out, 4 * 6, sec6_at)
    out += sec6_existing + sec6_added + sec6_term + dmg_blob

    # Translate and append the 10 DOA4 motion scripts, updating section 21's table in place.
    len4 = {**lengths, **DOA4_STRIP_OPS}
    for mot_id, _end_byte, _cls, _s6, _r20 in slope_rows:
        need(mot_id < 1024, f"DOA4 motion {mot_id:#x} is out of range")
        p = struct.unpack_from(">I", bin4, h4[21] + 4 * mot_id)[0]
        script = bytearray()
        while True:
            need(p + 2 <= len(bin4), f"unterminated DOA4 script for motion {mot_id:#x}")
            op = struct.unpack_from(">H", bin4, p)[0]
            if op == 0xffff:
                script += struct.pack("<H", 0xffff)
                break
            n = 0 if op in (0x6666, 0x7777) else len4.get(op, 0)
            args = [struct.unpack_from(">H", bin4, p + 2 + 2 * k)[0] for k in range(n)]
            p += 2 + 2 * n
            if op in DOA4_STRIP_OPS:
                continue
            if op == 3:
                need(args[0] in DOA4_SOUNDS, f"unmapped DOA4 sound {args[0]:#x} in motion {mot_id:#x}")
                args = [DOA4_SOUNDS[args[0]]]
            script += struct.pack(f"<{1 + len(args)}H", op, *args)
        if len(out) & 1:
            out.append(0)
        struct.pack_into("<I", out, h2[21] + 4 * mot_id, len(out))
        out += script

    # Rebuild section 0 and section 20 with the 10 appended slope-throw rows.
    sec0_added = b"".join(struct.pack("<HBBBBBB", mot_id, end_byte, cls, s6, 0, 0, 0)
                          for mot_id, end_byte, cls, s6, _r20 in slope_rows)
    sec20_added = b"".join(struct.pack("<6H", *r20) for _mot, _end, _cls, _s6, r20 in slope_rows)
    for sec, data in ((0, sec0_body + sec0_added + sec0_term), (20, sec20_body + sec20_added)):
        while len(out) % 16:
            out.append(0)
        struct.pack_into("<I", out, 4 * sec, len(out))
        out += data
    need(len(out) <= BIN_LIMIT, f"the BIN is {len(out):#x} bytes; the game has room for {BIN_LIMIT:#x}")

    # Splice the 10 byte-swapped DOA4 motions into free slots of her main MOT.
    idx2, _ = mot_parts(mot2)
    idx4, sz4 = mot_parts(mot4, ">")
    default2 = Counter(idx2).most_common(1)[0][0]
    out_mot = bytearray(mot2)
    placed = {}
    for mot_id, _end_byte, _cls, _s6, _r20 in slope_rows:
        need(mot_id < len(idx2) and idx2[mot_id] == default2, f"motion slot {mot_id:#x} is already used")
        need(mot_id < len(idx4), f"DOA4 MOT has no motion {mot_id:#x}")
        r4 = idx4[mot_id]
        while len(out_mot) % 4:
            out_mot.append(0)
        rec_at = len(out_mot)
        out_mot.extend(bytes(44 * 4))
        for k in range(44):
            c4 = struct.unpack_from(">I", mot4, r4 + 4 * k)[0]
            if not c4:
                continue
            if c4 not in placed:
                while len(out_mot) % 4:
                    out_mot.append(0)
                raw = mot4[c4:c4 + sz4[c4]]
                need(len(raw) % 2 == 0, f"DOA4 motion {mot_id:#x} channel {k} has odd length")
                placed[c4] = len(out_mot)
                words = struct.unpack(f">{len(raw) // 2}H", raw)
                out_mot.extend(struct.pack(f"<{len(words)}H", *words))
            struct.pack_into("<I", out_mot, rec_at + 4 * k, placed[c4])
        struct.pack_into("<I", out_mot, 4 * mot_id, rec_at)
    need(len(out_mot) <= MOT_LIMIT, f"the main MOT is {len(out_mot):,} bytes; the game has room for {MOT_LIMIT:,}")

    e1, e2, fall, land, fup = (base_moves + 2 * i for i in range(5))
    edges = (struct.pack("<6H3fB3x", character, 0x7f, e1, fall, land, fup, *DOA4_EDGE_GEOMETRY[0], 0) +
             struct.pack("<6H3fB3x", character, 0x7f, e2, fall, land, fup, *DOA4_EDGE_GEOMETRY[1], 0))
    return bytes(out), bytes(out_mot), edges


# ---- command list (DOA2U 0x447950 / 0x44798c / 0x4479c8, 0x28ae30) ----------
# DOA3 stores 8 pages per character (page 3 is Brad Wong's extra stance); DOA2U
# stores 7 pages (DOA3 pages 0, 1, 2, 4, 5, 6, 7). Each 48-byte entry is
# {en, jp, sit, inp, alt, moves[6], u8 completed, 3 pad}. DOA3 uses ASCII/CP932
# strings and X! analog markers; DOA2U uses UTF-16LE strings and 強X/中X markers
# (command_list_draw_input, 0x2903b0), 6F for Mid/Anti-air Kick Holds (sit 0x0e,
# 0x14), and sit 0x31 for "While crouching" (DOA3 0x36). Each non-null moves[k]
# pointer names the LAST u16 of a 0xffff-prefixed sequence (0x28b4c0 walks back).
DOA3_COMMAND_PAGES = (0, 1, 2, 4, 5, 6, 7)
COMMAND_LIST_HEADER = 40
COMMAND_LIST_ENTRY = 48
COMMAND_SIT_MAP = {0x36: 0x31, 0x31: 0x00}
COMMAND_KICK_HOLD_SITS = (0x0e, 0x14)


def command_list(image3, pages_ptr, counts_ptr, title="CHRISTIE", drop_prefixes=("2P+K", "8P+K")):
    """Convert a DOA3 fighter's command list to a relocatable DOA2U blob
    (command_list.bin): {u8 counts[7], u8 0, u32 page_offs[7], u32 title_off}
    followed by 48-byte entries (non-zero string/move pointers as file offsets),
    0xffff-prefixed move sequences, and a UTF-16LE string pool."""
    def cstr(va, encoding):
        if not va:
            return None
        end = image3.find(b"\x00", va)
        need(end != -1, f"unterminated command list string at {va:#x}")
        return image3[va:end].decode(encoding)

    def move_seq(va):
        if not va:
            return None
        seq, cur = [], va
        while cur >= 2:
            v = u16(image3, cur)
            if v == 0xffff:
                need(seq, f"empty command list move sequence at {va:#x}")
                return tuple(reversed(seq))
            r = move(v)
            need(r is not None, f"command list move {v:#x} has no DOA2U row")
            seq.append(r)
            cur -= 2
        raise ValueError(f"unterminated command list move sequence at {va:#x}")

    counts3 = struct.unpack_from("<8I", image3, counts_ptr)
    pages_data = []
    for pg3 in DOA3_COMMAND_PAGES:
        arr = u32(image3, pages_ptr + 4 * pg3)
        rows_out = []
        dropped_prev = False
        for j in range(counts3[pg3]):
            e = struct.unpack_from("<11IB", image3, arr + COMMAND_LIST_ENTRY * j)
            en = cstr(e[0], "ascii")
            jp = cstr(e[1], "cp932")
            sit = COMMAND_SIT_MAP.get(e[2], e[2])
            inp = cstr(e[3], "ascii")
            alt = cstr(e[4], "ascii")
            if sit != 0x0a and inp is not None and any(inp.startswith(p) for p in drop_prefixes):
                dropped_prev = True
                continue
            if en is None and dropped_prev:
                continue
            dropped_prev = False
            if sit in COMMAND_KICK_HOLD_SITS and inp == "4F":
                inp = "6F"
            if alt is not None:
                alt = re.sub(r"([FKP])!", lambda m: "\u5f37" + m.group(1), alt)
                need("!" not in alt, f"unconverted analog marker in {alt!r}")
            mvs = [move_seq(p) for p in e[5:11]]
            rows_out.append((en, jp, sit, inp, alt, mvs))
        need(len(rows_out) <= 0xff, f"command list page {pg3} exceeds u8 count")
        pages_data.append(rows_out)

    counts2 = [len(p) for p in pages_data]
    total_entries = sum(counts2)
    entries_end = COMMAND_LIST_HEADER + total_entries * COMMAND_LIST_ENTRY
    move_pool, move_offs = bytearray(), {}

    def put_moves(seq):
        if seq is None:
            return 0
        if seq not in move_offs:
            start = entries_end + len(move_pool)
            move_pool.extend(struct.pack(f"<{1 + len(seq)}H", 0xffff, *seq))
            move_offs[seq] = start + 2 * len(seq)  # points to the LAST u16 (0x28b4c0 walks backwards)
        return move_offs[seq]

    # Pre-register all move sequences so string_base is known before writing entries.
    entry_move_offs = [[[put_moves(seq) for seq in mvs] for *_r, mvs in page] for page in pages_data]
    str_base = entries_end + len(move_pool)
    str_pool, str_offs = bytearray(), {}

    def put_str(text):
        if text is None:
            return 0
        if text not in str_offs:
            str_offs[text] = str_base + len(str_pool)
            str_pool.extend((text + "\0").encode("utf-16le"))
        return str_offs[text]

    title_off = put_str(title)
    page_offs, entries_blob = [], bytearray()
    for page, page_mvs in zip(pages_data, entry_move_offs):
        if not page:
            page_offs.append(0)
            continue
        page_offs.append(COMMAND_LIST_HEADER + len(entries_blob))
        for (en, jp, sit, inp, alt, _mvs), mv_offs in zip(page, page_mvs):
            entries_blob.extend(struct.pack(
                "<11IB3x",
                put_str(en), put_str(jp), sit, put_str(inp), put_str(alt),
                *mv_offs, 0,
            ))

    head = struct.pack("<7BB7II", *counts2, 0, *page_offs, title_off)
    out = bytearray(head + entries_blob + move_pool + str_pool)
    while len(out) % 4:
        out.append(0)
    return bytes(out)


def extra_sounds(bank, samples):
    """Append missing op 3 samples to her bank. Each offset names a complete
    Xbox ADPCM record including the 32-byte size/format/loop header."""
    count = u32(bank, 0)
    offsets = [u32(bank, 4 + 4 * i) for i in range(count)]
    data = bytearray(bank[4 + count * 4:])
    for source, index in samples:
        need(index < u32(source, 0), "sound index outside bank")
        p = u32(source, 4 + 4 * index)
        end = p + 32 + u32(source, p)
        need(p and end <= len(source) and u16(source, p + 4) == 0x69, "bad ADPCM sample")
        offsets.append(4 + count * 4 + len(data))
        data += source[p:end]
    added = 4 * len(samples)
    return struct.pack(f"<{len(offsets)+1}I", len(offsets), *(p + added if p else 0 for p in offsets)) + data


def dummy_actions(image, delta, character):
    """DOA3's first two words are AI script indices (unchanged by convert_ai),
    the next two are moves. Each combo is a script and a UTF-16 input label."""
    def word(base):
        return u16(image, base + delta + character * 2)

    header = struct.pack("<4H", word(0x259c78), word(0x259cac),
                         move(word(0x26c930)), move(word(0x26c964)))
    start = u32(image, 0x259cf0 + delta + character * 4)
    combos = bytearray()
    for i in range(image[0x259d54 + delta + character]):
        script, label = struct.unpack_from("<II", image, start + i * 8)
        # Her last two strings begin with a DOA3-only op retired by convert_ai.
        if script in (0x51, 0x52):
            continue
        text = image[label:image.index(0, label)].decode("ascii").upper().encode("utf-16le")
        need(script < 0xfc and len(text) <= 14, "invalid dummy combo")
        combos += struct.pack("<I16s", script, text)
    return header + combos


# Helena's DOA2U bank ends at move 0x1c0. The two DOA3 pair poses are
# fighter-specific, so Christie's move() renumbering does not apply to them.
HELENA_TAG = ((0xf2, 0x29a), (0xf5, 0x297))  # intro, win: DOA3 move and motion
HELENA_FIRST = 0x1c1
HELENA_VOICE = 0x8225


def helena_poses(bin2, mot2, bin3, patch, lengths):
    """Extend Helena's stock moves and main MOT with just the two tag poses."""
    h2, h3 = header(bin2), header(bin3)
    moves, frames = rows(bin2, h2, 0, 8), rows(bin2, h2, 20, 12)
    need(len(moves) == HELENA_FIRST + 1 and len(frames) == HELENA_FIRST, "unexpected Helena move count")
    end = moves.pop()
    bank = bytearray(bin2)
    ops = scripts(bin3, h3, lengths)
    for action, motion in HELENA_TAG:
        p, q = h3[0] + 8 * action, h3[20] + 12 * action
        need(u16(bin3, p) == motion, "unexpected Helena pose")
        moves.append(bin3[p:p + 8])
        frames.append(bin3[q:q + 12])
        struct.pack_into("<I", bank, h2[21] + 4 * motion, len(bank))
        for _, op, args in ops[u32(bin3, h3[21] + 4 * motion)]:
            if op == 3 and args[0] == HELENA_VOICE:
                args = [VOICE + VOICES]
            bank += struct.pack(f"<H{len(args)}H", op, *args)
        bank += b"\xff\xff"
    moves.append(end)
    for section, records in ((0, moves), (20, frames)):
        bank += bytes(-len(bank) % 4)
        struct.pack_into("<I", bank, section * 4, len(bank))
        bank += b"".join(records)
    need(len(bank) <= BIN_LIMIT, "Helena's pose bank is too large")

    # The pair MOT starts with the win and intro. Each record stores 44
    # channel offsets after the data. Leave out the following tag throw.
    win, win_at, intro, intro_at = struct.unpack_from("<4I", patch)
    limit = intro_at + 44 * 4
    need((win, intro) == (HELENA_TAG[1][1], HELENA_TAG[0][1]) and win_at + 176 <= intro_at
         and limit <= len(patch), "unexpected Helena pair motions")
    base = len(mot2)
    need(base + limit <= 0x120000, "Helena's poses overlap the tag patch")
    mot = bytearray(mot2 + patch[:limit])
    for motion, record in ((win, win_at), (intro, intro_at)):
        struct.pack_into("<I", mot, 4 * motion, base + record)
        for p in range(record, record + 176, 4):
            channel = u32(patch, p)
            need(channel < record, "bad Helena pose channel")
            if channel:
                struct.pack_into("<I", mot, base + p, base + channel)
    return bytes(bank), bytes(mot)


def pose_lists(image, delta, character):
    """Win conditions, timed intros, both Story intro lists, then pose cameras.
    DOA3 0xe1..0xe7 and DOA2U 0x81..0x87 test the same one-based Story round."""
    out = bytearray()
    for base, count in ((0x2cc4e8, 4), (0x2cc9c0, 14), (0x2cccc0, 9), (0x2ccf80, 9)):
        p = u32(image, base + delta + 4 * character)
        for i in range(count):
            key, action = struct.unpack_from("<HH", image, p + i * 4)
            need((action == 0xffff) == (i == count - 1), "bad pose list terminator")
            if 0xe1 <= key <= 0xe7:
                key -= 0x60
            out += struct.pack("<HH", key, move(action))
    p = u32(image, 0x3e3d48 + (0xa58 if delta else 0) + 4 * character)
    for i in range(11):
        state, action, distance, mode, script, frames, flags = struct.unpack_from("<HHf4H", image, p + 16 * i)
        need(state == 2 if i == 10 else state == 0 and mode in (11, 12) and script == 0xffff,
             "unexpected pose camera")
        out += struct.pack("<HHfhh4H", state, move(action), distance, -1, -1, mode, script, frames, flags)
    # 0x110d20 and 0x110a10 read the partner move at +2 and the lead at +4.
    for i, base in enumerate((0x2cd318, 0x2cd720)):
        for lead, partner in ((character, 7), (7, character)):
            p = u32(image, base + delta + 4 * lead)
            while u16(image, p) != partner:
                need(u16(image, p) != 0xff, "missing partner pose")
                p += 16
            pair = []
            for fighter, action in zip((partner, lead), struct.unpack_from("<2H", image, p + 2)):
                if fighter == character:
                    pair.append(move(action))
                else:
                    need(action == HELENA_TAG[i][0], "unexpected Helena tag move")
                    pair.append(HELENA_FIRST + i)
            out += struct.pack("<4H", partner, *pair, 0)
            out += image[p + 8:p + 16]
    return out


def rumble_rows(x2, fighters, converted):
    """Fit DOA2U hit effects to her converted strikes. DOA3 chooses a generic
    effect by state (JP 0xbb3f0, EU 0xbb630), with no per-move effect list.
    Use the most frequent stock profile at the same attack class and damage,
    keeping each attack/defence pair together. Leave common moves to the game."""
    profiles = defaultdict(Counter)

    def strike(bank, h, action):
        row = h[0] + 8 * action
        kind, slot = bank[row + 3:row + 5]
        if kind not in (2, 3):
            return None
        return kind, bank[h[2] + 36 * slot + 35]

    for character, bank in fighters:
        stat = x2[0x6959c0 + character]
        start = u32(x2, 0x468698 + stat * 4)
        h = header(bank)
        for i in range(x2[0x4686d4 + stat]):
            p = start + 10 * i
            key = strike(bank, h, u16(x2, p))
            if key:
                profiles[key][bytes(x2[p + 2:p + 10])] += 1
    out = bytearray()
    h = header(converted)
    for action in range(0xe6, len(rows(converted, h, 0, 8))):
        key = strike(converted, h, action)
        if key:
            nearest = min((k for k in profiles if k[0] == key[0]), key=lambda k: abs(k[1] - key[1]))
            out += struct.pack("<H", action) + profiles[nearest].most_common(1)[0][0]
    return out
