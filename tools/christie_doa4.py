# SPDX-License-Identifier: GPL-3.0-or-later
"""Backport Christie's optional Dead or Alive 4 slope throws into DOA2U.

DOA3 has no slope throws for Christie, so near a drop she does her normal 5T.
DOA4 gives her a 4-phase ride-down and sheer-drop slope throw in gokei.bin
(big-endian, 34 sections; move rows 0x233..0x23a and 0x23d..0x23e) and
gokei.mot (the same 44-channel Hermite format, big-endian). DOA2U's engine
already runs 4-phase rows in g_ledge_throw_table (0x4417f0, 28 bytes each:
{ch, trig=0x7f, mv, fall, land, fup, probe, place, side, flag=0}).
"""
from collections import Counter
import struct

from christie_bank import BIN_LIMIT, MOT_LIMIT, header, mot_parts, move_rows, need, u32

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

    base_moves = move_rows(bin2, h2)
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
