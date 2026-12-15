# SPDX-License-Identifier: GPL-3.0-or-later
"""Renumber a Dead or Alive 3 fighter's CPU AI to DOA2U's moves.

Section 9 of a fighter's BIN points at the AI, which lies in section 29
(cpu_ai_side_reset, DOA2U 0x141e0): u32 +0x00 a table of 46 move tables by
situation, +0x0c the AI's parameters, +0x18 the lists of script ops 0x1e and
0x1f, +0x24 the script table. Script indices below 0xfc are the fighter's own
(0x12f30). Scripts are words {u16 op, u16 argument} run by cpu_ai_script_step
(DOA2U 0x16320, DOA3 Japan 0x14d50); the move an op issues goes to 0x7caa30,
which command_group_match (0x1cc90) reads as a move row. Ops 0 to 0x57 mean
the same in both games except 0x1d; DOA2U replaced DOA3's 0x58 to 0x69.
Nothing else in the AI changed, so a conversion renumbers moves in place.
"""
import struct

import christie_bank
from christie_bank import need, u16, u32

SITUATIONS = 46                         # the move tables 0x12e80, 0x14b30, 0x14c90, 0x149a0 read
PAIRS = (0x20, 0x21)                    # {u16 key, u16 move} to a key of 0 (0x149a0)
TRIPLES = (0x22, 0x23)                  # {u16 move, u16 move, u16 move} to a move of 0xffff (0x12eb0)
LIST_ROW, LIST_END = 6, 9               # {u8 weight, u8 test, u16 value, u8 kind, u8 levels} (0x18020)
SCRIPT_KINDS = 5                        # a kind below 5 issues the value as a move; 5 runs that script
# Ops whose argument is a move row: issued (0-7, 0x52, 0x53) or compared with
# the fighter's (0x14, 0x32) or the opponent's (0x33, 0x50, 0x51) current move.
ISSUE = {*range(8), 0x52, 0x53}
COMPARE = {0x14, *range(0x32, 0x34), *range(0x50, 0x52)}
MOVE_LIST = 0x43                        # argument n, then n words {u16 move, u16 skip}
SKIP = 0xffff                           # an op word the interpreter steps over
LAST_OP = 0x69                          # DOA3's interpreter switches on 0 to 0x69
NEVER = 0xffff                          # a move no fighter plays
# DOA3-only conditional ops, rewritten as their test failing: the script ends
# (DOA2U op 0x5d against an impossible health), skips the next word (0x3f 2)
# or goes on (SKIP).
END, SKIP_NEXT = (0x5d, 0xffff), (0x3f, 2)
DOA3_ONLY = {0x1d: SKIP_NEXT, **{k: END for k in (*range(0x58, 0x5c), 0x64, 0x65)},
             **{k: SKIP_NEXT for k in (*range(0x5c, 0x64), 0x68, 0x69)}, 0x66: (SKIP, 0), 0x67: (SKIP, 0)}


def put16(b, x, v):
    struct.pack_into("<H", b, x, v)


def move_rows(b):
    h = christie_bank.header(b)
    end = christie_bank.section_end(h, 0, len(b))
    while not any(b[end - 8:end]):      # convert_bin pads the section to 16 bytes
        end -= 8
    return (end - h[0]) // 8 - 1        # the last row ends the section


def convert_ai(bin2, notes=None, drop_moves=()):
    """A BIN from christie_bank.convert_bin, whose AI still names DOA3 moves, with the AI renumbered.

    Moves DOA2U lacks (or in drop_moves, in DOA2U numbering): an op issuing one is
    stepped over (and any script issuing a dropped move is retired), a list entry
    naming one gets weight 0 (never picked), a comparison or table row never matches."""
    out = bytearray(bin2)
    rows = move_rows(out)
    h = christie_bank.header(out)
    situations, _params, lists, scripts = (u32(out, h[9] + 12 * k) for k in range(4))
    done = set()                        # tables share bytes; each word is renumbered once
    count = notes if notes is not None else {}
    dropped = set(drop_moves)

    def renumber(x, keep=()):
        if x in done:
            return True
        done.add(x)
        v = u16(out, x)
        if v in keep:
            return True
        r = christie_bank.move(v)
        if r is None or r >= rows or r in dropped:
            count["moves dropped"] = count.get("moves dropped", 0) + 1
            return False
        put16(out, x, r)
        return True

    def weighted(p, drop_scripts=()):
        while out[p + 4] != LIST_END:
            need(out[p + 4] <= SCRIPT_KINDS, f"AI list entry at {p:#x} has kind {out[p + 4]}")
            if out[p + 4] < SCRIPT_KINDS and not renumber(p + 2):
                out[p] = 0
            elif out[p + 4] == SCRIPT_KINDS and u16(out, p + 2) in drop_scripts:
                out[p] = 0
            p += LIST_ROW

    table = []
    p = scripts
    while 0 < u32(out, p) < scripts:
        table.append(u32(out, p))
        p += 4
    script_at = {start: i for i, start in enumerate(table)}
    p, used, current, drop_scripts = min(table), set(), -1, set()
    while p < scripts:                  # the scripts fill the bytes before their table
        if p in script_at:
            current = script_at[p]
        op, arg = u16(out, p), u16(out, p + 2)
        need(op <= LAST_OP or op == SKIP, f"AI script word at {p:#x} has op {op:#x}")
        if op in (0x1e, 0x1f):
            used.add(arg)
        if op in DOA3_ONLY:
            struct.pack_into("<2H", out, p, *DOA3_ONLY[op])
            count["DOA3-only ops failed"] = count.get("DOA3-only ops failed", 0) + 1
        elif op in ISSUE and not renumber(p + 2):
            struct.pack_into("<2H", out, p, SKIP, 0)
            if christie_bank.move(arg) in dropped and current >= 0:
                drop_scripts.add(current)
        elif op in COMPARE and not renumber(p + 2):
            put16(out, p + 2, NEVER)
        elif op == MOVE_LIST:
            for x in range(p + 4, p + 4 + 4 * arg, 4):
                if not renumber(x):
                    put16(out, x, NEVER)
            p += 4 * arg
        p += 4
    for i in drop_scripts:
        struct.pack_into("<2H", out, table[i], *END)

    for k in range(SITUATIONS):
        p = u32(out, situations + 4 * k)
        if not p:
            continue
        if k in PAIRS:
            while True:
                if not renumber(p + 2, (NEVER,)):
                    put16(out, p + 2, NEVER)
                if u16(out, p) == 0:
                    break
                p += 4
        elif k in TRIPLES:
            while u16(out, p) != NEVER:
                for x in (p, p + 2, p + 4):
                    if not renumber(x, (NEVER,)):
                        put16(out, x, NEVER)
                p += 6
        else:
            weighted(p, drop_scripts)
    for i in used:
        weighted(u32(out, lists + 4 * i), drop_scripts)
    return bytes(out)
