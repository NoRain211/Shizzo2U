# SPDX-License-Identifier: GPL-3.0-or-later
"""Extract DOA3 per-fighter tables into DOA2U-ready blobs for Christie.

Reads DOA3's executable and fighter banks to produce Christie's throw links,
subtitles (win/intro poses plus both Continue lines), throw/hold cameras,
knock-back collision rows, Pause/Exercise command list, extra WVA voice cues,
Sparring dummy actions, Helena's two shared tag poses, pose/camera lists, and
fitted hit-rumble rows.
"""
from collections import Counter, defaultdict
import re
import struct

from christie_bank import (
    BIN_LIMIT, OWN_BANK, OWN_BANK3, VOICE, VOICES, header, move, need, put16, rows, scripts, u16, u32,
)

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


# ---- subtitles: win/intro poses and both Continue lines ----------------------
# Six language pointers {JP (cp932), EN, FR, DE, IT, ES (cp1252)} packed as
# 28-byte rows {u32 off[6], u16 action, u16 1} followed by NUL-terminated
# UTF-16LE strings for DOA2U's subtitle drawers (0xba910, 0xbabf0, 0xbaac0).
CONTINUE_LANGS = 6

# Helena's DOA2U bank ends at move 0x1c0. The two DOA3 pair poses and three
# Christie pair-throw rows are fighter-specific, so Christie's move()
# renumbering does not apply to them.
HELENA_TAG = ((0xf2, 0x29a), (0xf5, 0x297))  # intro, win: DOA3 move and motion
HELENA_TAG_THROW = ((0x1c1, 0x2cb), (0x1c2, 0x2cc), (0x1c3, 0x2cd))  # thrower, victim, partner
HELENA_FIRST = 0x1c1
HELENA_TAG_THROW_FIRST = HELENA_FIRST + len(HELENA_TAG)
HELENA_VOICE = 0x8225


def subtitle_texts(image3, row_ptr):
    """NUL-terminated UTF-16LE for JP, EN, FR, DE, IT and ES, including spacing codes."""
    for lang in range(CONTINUE_LANGS):
        p = u32(image3, row_ptr + 4 * lang)
        end = image3.find(b"\0", p)
        need(p != 0 and end != -1, f"bad subtitle pointer for language {lang}")
        text = image3[p:end].decode("cp932" if lang == 0 else "cp1252")
        yield text.encode("utf-16le") + b"\0\0"


def pose_subtitles(image3, continue_row, character):
    """Nine Christie rows and one Helena tag row per list (20), then both Continue rows (2)."""
    # DOA3 0x58fc0 / 0x59690: both pointer tables move with the Continue rows.
    delta = continue_row - 0x30b4c0
    sub_rows = []
    for table, tag in ((0x30afd8, 1), (0x30c7e8, 0)):
        p = u32(image3, table + delta + 4 * character)
        for _ in range(9):
            action = move(u16(image3, p + 24))
            need(action is not None and action != 0xffff, "bad Christie subtitle move")
            sub_rows.append((p, action))
            p += 28
        need(u16(image3, p + 24) == 0xffff, "unexpected Christie subtitle count")
        p = u32(image3, table + delta + 4 * 7)
        while u16(image3, p + 24) != HELENA_TAG[tag][0]:
            need(u16(image3, p + 24) != 0xffff, "missing Helena tag subtitle")
            p += 28
        sub_rows.append((p, HELENA_FIRST + tag))
    sub_rows.append((continue_row, VOICE + 0x19))
    sub_rows.append((continue_row + 24, VOICE + 0x1a))
    out = bytearray(28 * len(sub_rows))
    for i, (p, action) in enumerate(sub_rows):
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


def throw_cameras(image3, rows3, cam_tables, move_map=None):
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
        mv2 = move(mv3) if move_map is None else move_map.get(mv3)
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


# ---- command list (DOA2U 0x447950 / 0x44798c / 0x4479c8, 0x28ae30) ----------
# DOA3 stores 8 pages per character (page 3 is Brad Wong's extra stance); DOA2U
# stores 7 pages (DOA3 pages 0, 1, 2, 4, 5, 6, 7). Each 48-byte entry is
# {en, jp, sit, inp, alt, moves[6], u8 completed, 3 pad}. DOA3 uses ASCII/CP932
# strings and X! analog markers; DOA2U uses UTF-16LE strings and 強X/中X markers
# (command_list_draw_input, 0x2903b0), 6F for Mid/Anti-air Kick Holds (sit 0x0e,
# 0x14), and sit 0x31 for "While crouching" (DOA3 0x36). DOA2U has no "While
# running" label (DOA3 sit 0x31, slot 6 of its 6-language situation table), so
# DOA3 0x31 maps to COMMAND_SIT_RUNNING (0x39, unused in DOA2U 0x28cf30/0x28af40)
# and the 6 localized strings are stored in the v2 header for christie_ui.c's
# 0x28cf30 hook. Each non-null moves[k] pointer names the LAST u16 of a
# 0xffff-prefixed sequence (0x28b4c0 walks back).
DOA3_COMMAND_PAGES = (0, 1, 2, 4, 5, 6, 7)
COMMAND_LIST_HEADER = 40
COMMAND_LIST_HEADER_RUNNING = COMMAND_LIST_HEADER + 4 * CONTINUE_LANGS
COMMAND_LIST_ENTRY = 48
COMMAND_SIT_RUNNING = 0x39
COMMAND_SIT_RUNNING_SLOT = 6
COMMAND_SIT_MAP = {0x36: 0x31, 0x31: COMMAND_SIT_RUNNING}
COMMAND_KICK_HOLD_SITS = (0x0e, 0x14)


def command_list(image3, pages_ptr, counts_ptr, title="CHRISTIE", drop_prefixes=("2P+K", "8P+K"),
                 sit_tables=None):
    """Convert a DOA3 fighter's command list to a relocatable DOA2U blob
    (command_list.bin): {u8 counts[7], u8 flags, u32 page_offs[7], u32 title_off}
    plus, when sit_tables is given (flags = 1), 6 u32 offsets to DOA3's
    localized "While running" situation strings (JP..ES); followed by 48-byte
    entries (non-zero string/move pointers as file offsets), 0xffff-prefixed
    move sequences, and a UTF-16LE string pool."""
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

    running_sits = None
    if sit_tables is not None:
        running_sits = []
        for lang in range(CONTINUE_LANGS):
            lang_tbl = u32(image3, sit_tables + 4 * lang)
            need(lang_tbl != 0, f"missing DOA3 situation table for language {lang}")
            text = cstr(u32(image3, lang_tbl + 4 * COMMAND_SIT_RUNNING_SLOT), "cp932" if lang == 0 else "cp1252")
            need(bool(text), f"missing DOA3 running situation text for language {lang}")
            running_sits.append(text)

    counts3 = struct.unpack_from("<8I", image3, counts_ptr)
    pages_data = []
    has_running = False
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
            if sit == COMMAND_SIT_RUNNING:
                has_running = True
            if sit in COMMAND_KICK_HOLD_SITS and inp == "4F":
                inp = "6F"
            if alt is not None:
                alt = re.sub(r"([FKP])!", lambda m: "\u5f37" + m.group(1), alt)
                need("!" not in alt, f"unconverted analog marker in {alt!r}")
            mvs = [move_seq(p) for p in e[5:11]]
            rows_out.append((en, jp, sit, inp, alt, mvs))
        need(len(rows_out) <= 0xff, f"command list page {pg3} exceeds u8 count")
        pages_data.append(rows_out)

    need(not has_running or running_sits is not None,
         "command list has running entries (sit 0x31) without sit_tables")
    header_size = COMMAND_LIST_HEADER_RUNNING if running_sits is not None else COMMAND_LIST_HEADER
    counts2 = [len(p) for p in pages_data]
    total_entries = sum(counts2)
    entries_end = header_size + total_entries * COMMAND_LIST_ENTRY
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
    running_offs = [put_str(text) for text in running_sits] if running_sits is not None else []
    page_offs, entries_blob = [], bytearray()
    for page, page_mvs in zip(pages_data, entry_move_offs):
        if not page:
            page_offs.append(0)
            continue
        page_offs.append(header_size + len(entries_blob))
        for (en, jp, sit, inp, alt, _mvs), mv_offs in zip(page, page_mvs):
            entries_blob.extend(struct.pack(
                "<11IB3x",
                put_str(en), put_str(jp), sit, put_str(inp), put_str(alt),
                *mv_offs, 0,
            ))

    flags = 1 if running_sits is not None else 0
    head = struct.pack("<7BB7II", *counts2, flags, *page_offs, title_off)
    if running_offs:
        head += struct.pack(f"<{CONTINUE_LANGS}I", *running_offs)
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

    hdr = struct.pack("<4H", word(0x259c78), word(0x259cac),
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
    return hdr + combos


def helena_poses(bin2, mot2, bin3, patch, lengths, sounds=None):
    """Extend Helena's stock moves and main MOT with the two tag poses, plus
    her Christie special tag throw rows, throw damage row, and motion scripts."""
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

    if sounds is not None:
        p6 = h2[6]
        while p6 + 24 <= len(bin2) and u32(bin2, p6 + 8) != 0xffffffff:
            p6 += 24
        need(p6 + 24 <= len(bin2), "unterminated Helena section 6")
        s6_slot = (p6 - h2[6]) // 24
        s6_src_slot = bin3[h3[0] + 8 * HELENA_TAG_THROW[0][0] + 4]
        s6_src = h3[6] + 24 * s6_src_slot
        f0, b4, dmg_off, b12, f16, u20 = struct.unpack_from("<f4sI4sfI", bin3, s6_src)
        dmg_end = bin3.find(b"\xff", dmg_off)
        need(dmg_end != -1, f"unterminated Helena tag throw damage list at {dmg_off:#x}")
        bank += bytes(-len(bank) % 16)
        sec6_at = len(bank)
        sec6_existing = bin2[h2[6]:p6]
        sec6_term = bin2[p6:p6 + 24]
        dmg_at = sec6_at + len(sec6_existing) + 48
        struct.pack_into("<I", bank, 4 * 6, sec6_at)
        bank += sec6_existing + struct.pack("<f4sI4sfI", f0, b4, dmg_at, b12, f16, u20) + sec6_term
        bank += bin3[dmg_off:dmg_end + 1]
        for idx, (action, motion) in enumerate(HELENA_TAG_THROW):
            p, q = h3[0] + 8 * action, h3[20] + 12 * action
            need(u16(bin3, p) == motion, "unexpected Helena tag throw row")
            row = bytearray(bin3[p:p + 8])
            if idx < 2:
                need(row[4] == s6_src_slot, "mismatched Helena tag throw section 6 slot")
                row[4] = s6_slot
            moves.append(bytes(row))
            frames.append(bin3[q:q + 12])
            if len(bank) & 1:
                bank.append(0)
            struct.pack_into("<I", bank, h2[21] + 4 * motion, len(bank))
            for _, op, args in ops[u32(bin3, h3[21] + 4 * motion)]:
                if op == 3:
                    cue = args[0]
                    if cue >> 8 == OWN_BANK3:
                        args = [OWN_BANK << 8 | (cue & 0xff)]
                    else:
                        need(cue in sounds, f"unmapped Helena tag throw sound {cue:#x}")
                        if sounds[cue] is None:
                            continue
                        args = [sounds[cue]]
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


# ---- victory pose cameras (DOA2U g_character_win_camera_tables 0x63f5e8) -----
# DOA3's per-character table (JP 0x3ec608, EU 0x3ed060) maps character ->
# {pose_ptrs, count} -> {variant_ptrs, count} -> 76-byte camera trajectory
# (start/end pitch, yaw, roll, fov, dist, target xyz, blend, plus u32 frames).
# DOA2U appends a trailing u32 orbit limit at +0x4c (0 for unclamped, matching
# Hitomi's official DOA3 -> DOA2U conversion), making 80-byte records.
WIN_CAMERA_RECORD3 = 76
WIN_CAMERA_POSES = 9


def win_cameras(image, delta, character):
    """Her 9 DOA3 victory-pose camera records padded to DOA2U's 80-byte layout."""
    desc = u32(image, 0x3ec608 + (0xa58 if delta else 0) + 4 * character)
    need(desc != 0 and desc + 6 <= len(image), "missing win camera descriptor")
    arr, count = struct.unpack_from("<IH", image, desc)
    need(count == WIN_CAMERA_POSES and arr != 0 and arr + 4 * count <= len(image),
         "unexpected win camera count")
    out = bytearray()
    for i in range(count):
        sub = u32(image, arr + 4 * i)
        need(sub != 0 and sub + 6 <= len(image), "bad win camera pose pointer")
        var_arr, var_count = struct.unpack_from("<IH", image, sub)
        need(var_count == 1 and var_arr != 0 and var_arr + 4 <= len(image),
             "unexpected win camera variants")
        rec_ptr = u32(image, var_arr)
        need(rec_ptr != 0 and rec_ptr + WIN_CAMERA_RECORD3 <= len(image),
             "bad win camera record pointer")
        rec = image[rec_ptr:rec_ptr + WIN_CAMERA_RECORD3]
        need(struct.unpack_from("<i", rec, 72)[0] > 0, "non-positive win camera duration")
        out += rec + b"\0\0\0\0"
    return bytes(out)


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
