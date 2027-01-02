#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Make Christie playable from your own Dead or Alive 3 disc.

DOA2U's disc still lists Christie, DOA3's fighter, and carries two of her DOA3
costumes, but not her moves. This tool converts her move bank, motions and
three costumes (C1, C2, C2 alt) from your DOA3 ISO or extracted disc (Japan or
Europe release), plus her two DOA3 costumes (C3, C3 alt) from your DOA2U disc,
into private/christie/, where the game finds them (recomp-runtime/christie.c)
and gives her a slot on Character Select. Build the game first: it reads the
DOA2U disc in private/play-disc. Nothing it writes may be committed.

    python tools/import_christie.py F:/DOA3/doa3.iso
    python tools/import_christie.py F:/DOA3/doa3.iso F:/DOA4/doa4.iso
    python tools/import_christie.py F:/DOA3/doa3.iso --doa4 F:/DOA4/doa4.iso
"""
import argparse
import hashlib
import os
import struct
import sys
import tempfile

import christie_ai
import christie_bank
import christie_doa4
import christie_model
import christie_tables
import xbe_info
from disc_source import Folder, open_source

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
CHRISTIE = 20
# DOA2U (DOA2.xbe): a fighter's (BIN, MOT) file ids, three pairs behind the
# first pointer of its 8-byte row; a file id's archive (u8) and entry (u16 at
# +2); and the costumes the disc installs: {u8 character, 0, u8 0xa0 + n, 0,
# u32 XPR id, u32 CAT id, sizes}, 20 bytes each.
FILE_LISTS, FILE_TABLE, INSTALLED = 0x693b50, 0x69f120, 0x694018
COMMON_SCRIPTS, COMMON_MOTIONS = 1, 2   # anime_cm.bin and comon.mot (common_files_load, 0xd35c0)
# Sprites: a sprite id is group << 16 | index, its 12-byte rectangle {left,
# top, right, bottom, u16 texture} is in the group's table at 0x686698; group
# 1 (the fight's) is loaded from spgame.xpr and group 4 (Character Select's)
# from spchrsel.xpr. Christie's select icon is the first sprite of her row of
# the select grid's template (20 bytes a row from 0x6e0c28, sprites from +4);
# the life bar's faces are per character at 0x68ee08 and 0x68ee88.
SPRITE_RECTS, SELECT_TEMPLATE, CHRISTIE_ROW = 0x686698, 0x6e0c28, 16
FACE_TABLES, FRAME_DONOR = (0x68ee08, 0x68ee88), 13          # Ayane's frames
SPRITE_FILES = {1: "spgame.xpr", 4: "spchrsel.xpr"}
ARCHIVES = ("DOA2/datadvd.afs", "DOA2/datahdd.afs", "DOA2/datahdd2.afs")
# The fighters both games have, as DOA2U characters; Hitomi is the last but one.
SHARED = (*range(10), 12, 13, 21, 24)
HITOMI = SHARED.index(21)
# DOA3's executable, Japan then Europe: its common reaction records, the
# pointer to Christie's body table, its throw-link table (146 rows), its
# knock-back lists (a pointer per character), its camera table descriptors
# (5 {count, pointer} pairs: scripts then channels 0 to 3), its launch rows
# (the 0xaa both releases share), its throw-camera lists (a pointer per
# character), entry 0x2f of its Continue subtitle table (6 language pointers),
# its 6-language Exercise situation-label pointer table, and its command list
# page/count tables (0x68 bytes apart, per character).
DOA3_TABLES = ((0x2c94e0, 0x2dc5c8, 0x21e3f8, 0x2d1dc8, 0x3dcaf8, 0x2d95a0, 0x3e3c48, 0x30b4c0, 0x21c77c, 0x26c6c0),
               (0x2c9ee8, 0x2dcfc8, 0x21ed38, 0x2d27d0, 0x3dd550, 0x2d9fa0, 0x3e46a0, 0x30bed0, 0x21d0bc, 0x26d0c0))
# Character Select's camera scripts for her, while the cursor is on her and
# once picked: DOA3's, and DOA2U's (g_camera_scripts) of the same shapes
# (Helena's) that take their values. christie.c points their streams at them.
CAMERAS3, CAMERA_SCRIPTS, CAMERA_TEMPLATES = (0x2b0, 0x2c3), 0x61fd70, (0x1e2, 0x1f1)
REACTIONS = "4fa47082c305535f12a10e3ad67efd5a0136f8172ffc1319a78b879a73a8377c"
BODY = "af27d8acca8b479298b2897905e41fb5082a954d9c7f17073945ffaa373fe6fa"
LINKS, LINK_ROWS = "f8b88ef0c893038082fd46affa876d1ffcf9e89171ac3ae48cd8936b9469efb2", 146
COLLISIONS, COLLISION_ROWS = "76f66bc1af80cca7954f7d10d7f715d4a6ea9d04c223c87660228bd3a608d1e5", 48
LAUNCHES, LAUNCH_ROWS = "a54ad9d0d677f352438832e0409c5c7b01d3219e8d7ccb916066828463fce243", 0xaa
THROW_CAMERAS, THROW_CAMERA_ROWS = "82bedc5a422aff5dee67e4508f6e27c17809e6425fda430df481ac18fc092fda", 44
# Christie's BIN, main MOT and her two other MOTs in DOA3's loadfile.afs, by size and hash.
DOA3_FILES = (
    (68986, "43232c3b65ae6f1dc586759503fad652ffdc2dc7a47ce67d1f6d383c79f62c81"),
    (1523452, "fc80abd678aa71642b30fa960326f2aac9320dd72341dfb845b469f5635cb598"),
    (527488, "dfef4b0773b059bd6b45e62903d7d791173e7cd386c79597f87a116396c24ee7"),
    (26608, "3d8a067b62af9e1c72352724e7a2461fce12788aeeb40d578fccb94d9806ef01"),
)
# Her first three DOA3 costumes (C1, C2, C2 alt) in loadfile.afs as (XPR, CAT = +1) pairs;
# C3 and C3 alt follow from DOA2U's installed costume table.
DOA3_COSTUMES = (763, 768, 773)
# Christie's 8P+K (0xe6) and 2P+K (0xe7) Jakeiho sidesteps: DOA2U has no sidesteps.
SIDESTEPS = (0xe6, 0xe7)
# DOA2U hold damage scaling matching Hitomi's official DOA3 -> DOA2U sec7
# conversion (45 -> 58, [20, 25] -> [28, 30], [20, 10] -> [30, 15]; s7[0..3] stay raw).
HOLD_DAMAGE = {
    4: (58,),
    5: (58,),
    6: (28, 30),
    7: (28, 30),
    8: (30, 15),
    9: (28, 30),
    10: (28, 30),
    11: (28, 30),
}
# Common SFX (< 0x1000) that sound_map() misses because shared DOA3/DOA2U scripts
# differ in surrounding ops: 0x4e exists natively in DOA2U game_se.wva (cat 0x25);
# 0x58 is DOA3-only and dropped by all shared fighters in DOA2U (placing either in
# voice bank 0x18 triggers DOA2U's 0x1000..0x1fff voice choke, truncating 7K's 0x180c).
COMMON_SOUND_OVERRIDES = {0x4e: 0x4e, 0x58: None}
# Partner voice cues (>= 0x1000) not present in DOA2U's voice banks, appended to voice_go.wva.
EXTRA_VOICE_CUES = (0x1c03, 0x1c05, 0x2002, 0x200e, 0x1008)
# DOA2U-native replacements for DOA3-only common hit/guard reactions, derived
# from Team Ninja's DOA3 -> DOA2U conversions across the 14 shared fighters
# (especially Hitomi). Guard-break reactions (0x88 on 4P+K, 0x8a on 3P+KK/7P,
# all mid strikes) become normal mid guard (0x1); ground and air reactions map
# per hit-slot column (front vs. back, NH vs. CH).
GROUND_REACTION_OVERRIDES = {
    0x88: {2: 0x1},                                             # 30f GB -> mid block (4P+K)
    0x8a: {2: 0x1},                                             # 20f GB -> mid block (3P+KK, 7P)
    0x168: {0: 0x164, 3: 0x164},                                # front KD (PP2K6K, 2F+K6K, etc.)
    0x16a: {0: 0x14c, 1: 0x14e, 3: 0x14c, 4: 0x14e},            # 6F+K Hit 2 KD (Hitomi mapping)
    0x22f: {5: 0x40, 7: 0x40},                                  # 3P vs. crouching -> critical stun
    0x230: {0: 0x192, 1: 0x193, 3: 0x192, 4: 0x193},            # PKKK / HP knockback
    0x231: {0: 0x192, 1: 0x193, 3: 0x82, 4: 0x193,              # 4P+K / HKK / slams (CH -> 0x82)
            5: 0x192, 6: 0x193, 7: 0x192, 8: 0x82, 9: 0x193},
}
AIR_REACTION_OVERRIDES = {
    0x232: {10: 0x1a6, 11: 0x1af},                              # air slam -> DOA2U air KB (ln=0x3)
    0x233: {10: 0x1a6, 11: 0x1af},                              # air slam -> DOA2U air KB (ln=0x3)
    0x234: {10: 0x18c, 11: 0x18d},                              # air slam -> Hitomi DOA2U air KB
    0x235: {10: 0x166},                                         # air slam -> DOA2U air KB (ln=0xe)
}
REACTION_OVERRIDES = {**GROUND_REACTION_OVERRIDES, **AIR_REACTION_OVERRIDES}
# Expected outputs from both supported releases.
RESULTS = {
    "christie.bin": "be40e6f69be47a85ec1addb976a1f4a137976fa181db726df00db465add24b3d",
    "christie.mot": "d8430c6016ac0686e5d8c125810a017e549c42994f497b77357f164e4e8382f4",
    "m_christie.mot": DOA3_FILES[2][1],
    "c_christie.mot": DOA3_FILES[3][1],
    "cos00.xpr": "59493f6c182702f174147e4febd61e3ac8dfe1d220a0d96bb499785793c7cd94",
    "cos00.cat": "57bf374f68fc57e694aa83c6d5b6b5b03cfa966887eaede2aba91665098ee0f1",
    "cos01.xpr": "b2ae0277a90aed4ca16f60481ce9cc49af034d3d4cac9659dede512cc79da409",
    "cos01.cat": "75696a50b29b3c7e73ddb12a7d8b74ac00cc5b1da74f0e75ec6e8b71baf416e4",
    "cos02.xpr": "347b70d9db5ffb0536b2aa16f6ab7e5c27a6d30ccc98baebe690448459cb2304",
    "cos02.cat": "8c65672c49898dd3d6398994dd1f028b008fccb1666a154e10113c06aca64faa",
    "cos03.xpr": "af6d27352bd402fb0e2e8c62710f8067bb09f6dd11ac1b980064c19ec67cf62a",
    "cos03.cat": "ee61516fde65f1ede2269b32d2daebf95977d0d642a7f1a4d892a04b614b45da",
    "cos04.xpr": "9c4a958e0be50b910057f18a34f9056ef1dd117279f52c9826e590e5c66372b8",
    "cos04.cat": "55b3d29585ce828e7acdc978e231a76999aa97e78f27f2ec8a1fdee5eab607b1",
    # The life bar's face, one per face set: 64 x 64 ARGB, row by row.
    "face0.argb": "26995b3c1690399f943c294db3064e9c01da5be2d2e669e8bc02afe2383eaf71",
    "face1.argb": "631358e7b07fd81bcdf77f8a01bdf051eaa6c3d15dfe6ccf996329bfb02ef0fa",
    # Her rows of the throw-link table (christie_bank.throw_links), 20 bytes each.
    "links.bin": "126f43be1a9728906d7f797cca9ade5a6d38660c0186bc3eacd6added1697515",
    # Her sound bank with the five missing partner voice cues appended.
    "voice_go.wva": "77ff1136c50eae886c8ad5855126693a4384075b6fd4d68db1eca99ab153a9d8",
    # Her knock-back rows (christie_bank.collision_rows), 16 bytes each.
    "collisions.bin": "6bf603f920828fd0099447cf0efbabfb2628db3951499eb2cb712838d9e4b790",
    # Her intro, win and loss lines, followed by Helena's tag win line.
    "voice.afs": "ff2f4ad86cdc2bc06b43152a231af3c753d8a766922971827c22b787c7db9747",
    # Her Character Select camera scripts (camera_script), 0xa0 bytes on her and 0xe0 once picked.
    "cameras.bin": "f66dc5671bd3d8701c745eb23b86060dad216f306efa6341b4ca62f2e67c2b6e",
    # DOA2U's common motions and scripts with the DOA3 ones her reactions play.
    "comon.mot": "03ec3db1a16adc9de374c8a7c1c35fcfcde84c34e55b8ce0e3b433d51b1017fc",
    "anime_cm.bin": "46888dab703adb56dff739905344c6fd1bc271838842bd202c481902eeb4f18a",
    # Her DOA3 throw/hold camera rows, scripts and streams (christie_tables.throw_cameras).
    "throw_cameras.bin": "b8a32886f415f65fcdf130b072bbbe6009df44bf704f40512df93835328bf754",
    # Her DOA3 Pause / Exercise command list (christie_tables.command_list), minus 2P+K / 8P+K sidesteps.
    "command_list.bin": "d00c634a76713cb2a2e1e475895097e14cffd246142c3a077b84cb73bb8a7999",
    "launches.bin": "9003072aeda178670e0d6560ecc3a398dac652f3ad81491e1bc717b540ce4c86",
    "dummy.bin": "107d5a4f8d5f23e0d10f19d9bacf92b91a1876114be6abd23f3c73f37684d18b",
    "poses.bin": "4a9d5138be64ccd674d15b172f1f8830268df96aa921a683b20307b266cfa3d6",
    "rumble.bin": "7815e8dd85b76b34eb2e009acfde8db05b9f30019073cdc386a0a057b1d6c67b",
    "helena.bin": "7d2c3e29c3099dc0b1e81215e5f46d6d880d4143b844bc1f7ff0736183d5b7c0",
    "helena.mot": "2f3198cf782cd6e1803fb24f4c24a14404d476560b543626ce82337f4ed0b585",
    # Her pose subtitles (20 rows) plus both Continue lines (2 rows) in 6 languages.
    "subtitles.bin": "461ca2a96b6f820b0ec3223c32d4303de928fb78e43bccd909a0c6b7e62d16ee",
    # Her 9 DOA3 victory-pose camera trajectories (christie_tables.win_cameras), 80 bytes each.
    "win_cameras.bin": "1693005b72d2d4d0e1b38dc0d65946c660260b91f06bac1cea94f09008e53a69",
    # Pair motion patches (t_go_hi.mot, t_hi_go.mot) and Helena's Christie pair-throw camera.
    "tag_ch.mot": "58928babb8d9709f4b4f43c24dabefba5833f83f85395b3e8ac3dd582d20cd5a",
    "tag_hc.mot": "e9fdca0546228db1410d75a230688feeb12efc991e5cb2ae47d7b590bd2cb7fa",
    "helena_cameras.bin": "46d2b29c55007c33b42fcf62e12768f688a771731a55cbc63ce2db934f8fdd8e",
}
# Optional DOA4 files for her 4-phase slope throws (anm.afs/gokei.bin, mot.afs/gokei.mot).
DOA4_FILES = (
    ("anm.afs", "gokei.bin", 123308, "96261e842510e6f65970179a5a6cda646152b4eb96c32edad84f6f0c2ec14f71"),
    ("mot.afs", "gokei.mot", 1990400, "52e504d914e0aa368fe954303219cc89c7e9171b5aa66a3dc50dc6a7ba42fa4b"),
)
RESULTS_DOA4 = {
    "christie.bin": "33eaf354306d98ec40fb30ebeb5903d2d11b4814d634c96c6b6fe13f7729b045",
    "christie.mot": "fc6933cb0d5ded5e52dac027e6941ffdba822e7e3ce63cb45b5854b02e4d0e7e",
    # Her 4-phase slope-throw rows for g_ledge_throw_table (christie_bank.doa4_slope_throws).
    "edges.bin": "d7b4ff14c8c363bf3b311ef034ddfbb83c63b584b7b3d4874628c88bc27f882d",
}


SECTOR = 0x800


def afs_archive(entries):
    """An AFS archive: "AFS\\0", the count, {offset, size} per entry, then the
    entries from sector 1 on, each starting a sector (CRI's ADXF counts them so)."""
    head = b"AFS\0" + struct.pack("<I", len(entries))
    at, body = SECTOR, b""
    for data in entries:
        head += struct.pack("<II", at, len(data))
        padded = data + b"\0" * (-len(data) % SECTOR)
        body += padded
        at += len(padded)
    if len(head) > SECTOR:
        raise ValueError("too many entries for one header sector")
    return head + b"\0" * (SECTOR - len(head)) + body


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def camera_values(script):
    """Where a camera script's values are: its set, line and curve ops (1, 2
    and 3), words {u16 op, u16 words} with the values behind."""
    x = 0
    while x + 4 <= len(script):
        op, words = struct.unpack_from("<2H", script, x)
        if op in (1, 2, 3) and words:
            yield x
        x += 4 * max(words, 1)


def camera_script(template, script3):
    """DOA2U's camera script `template` with the values of DOA3's script3.
    The games number the other ops and the scripts they link differently, so
    only the look-at point, the camera's path and its lens are taken.
    script3 may run on into the next script."""
    out = bytearray(template)
    theirs = camera_values(script3)
    for x in camera_values(template):
        y = next(theirs, None)
        if y is None or template[x:x + 4] != script3[y:y + 4]:
            raise ValueError("the camera scripts are not of the same shape")
        size = 4 * struct.unpack_from("<H", template, x + 2)[0]
        out[x:x + size] = script3[y:y + size]
    return bytes(out)


# An Xbox has 64 MiB of memory (a debug kit 128 MiB): no section of a real executable ends past it.
MAX_IMAGE = 128 << 20


def image(xbe):
    """An Xbox executable as it is loaded: its sections at their addresses."""
    if xbe is None or xbe[:4] != b"XBEH":
        raise ValueError("no Xbox executable")
    _base, sections = xbe_info.load(xbe)
    end = max(virtual + size for virtual, size, _on_disc, _offset, _name in sections)
    if end > MAX_IMAGE:
        raise ValueError(f"the executable's sections end at {end:#x}, past an Xbox's memory")
    out = bytearray(end)
    for virtual, _size, on_disc, offset, _name in sections:
        out[virtual:virtual + on_disc] = xbe[offset:offset + on_disc]
    return bytes(out)


MAX_AFS_ENTRIES = 65536


class Afs:
    """An AFS archive on a disc, read in place: its entries and their names."""

    def __init__(self, source, path):
        self.source, self.path = source, path
        head = source.read_at(path, 0, 8)
        if head is None or len(head) < 8 or head[:3] != b"AFS":
            raise ValueError(f"{path} is not on the disc")
        count = struct.unpack_from("<I", head, 4)[0]
        if count == 0 or count > MAX_AFS_ENTRIES:
            raise ValueError(f"{path} has invalid AFS entry count {count}")
        table_len = 8 * count + 8
        table = source.read_at(path, 8, table_len)
        if table is None or len(table) < table_len:
            raise ValueError(f"{path} has a truncated AFS table")
        self.entries = [struct.unpack_from("<II", table, 8 * i) for i in range(count)]
        names_at, names_size = struct.unpack_from("<II", table, 8 * count)
        if not names_at:                    # some archives keep that pair before the first file
            first_off = self.entries[0][0]
            pair = source.read_at(path, first_off - 8, 8) if first_off >= 8 else None
            if pair is None or len(pair) < 8:
                raise ValueError(f"{path} has a truncated AFS name pointer")
            names_at, names_size = struct.unpack("<II", pair)
        if names_size < 48 * count or names_size > 48 * MAX_AFS_ENTRIES:
            raise ValueError(f"{path} has invalid AFS name table size {names_size}")
        names = source.read_at(path, names_at, names_size)
        if names is None or len(names) < 48 * count:
            raise ValueError(f"{path} has a truncated AFS name table")
        self.names = [names[48 * i:48 * i + 32].split(b"\0")[0].decode("latin-1").lower() for i in range(count)]

    def read(self, index):
        data = self.source.read_at(self.path, *self.entries[index])
        if data is None or len(data) != self.entries[index][1]:
            raise ValueError(f"{self.path} entry {index} is truncated")
        return data

    def named(self, name):
        if name not in self.names:
            raise ValueError(f"{self.path} has no {name}")
        return self.read(self.names.index(name))

    def matching(self, size, digest):
        """The entry of that size and SHA-256."""
        for index, (_offset, length) in enumerate(self.entries):
            if length == size:
                data = self.read(index)
                if sha256(data) == digest:
                    return data
        raise ValueError(f"{self.path} does not hold Christie's files of the Japan and Europe releases")


def doa3_tables(x3):
    """DOA3's common reaction records, Christie's body table, the throw links,
    her knock-back rows, her Character Select camera scripts, the launch rows,
    and her throw-camera rows and camera table pointers."""
    def pointed(pointer, size):
        return x3[struct.unpack_from("<I", x3, pointer)[0]:][:size] if pointer + 4 <= len(x3) else b""

    for reactions, body_pointer, links, collisions, cam_desc, launches, throw_cams, cont_subs, sit_tables, cmd_pages in DOA3_TABLES:
        table = x3[reactions:reactions + 16 * christie_bank.N3]
        body = pointed(body_pointer, 0x110)
        link_table = x3[links:links + christie_tables.LINK_ROW * LINK_ROWS]
        rows = pointed(collisions + 4 * CHRISTIE, christie_tables.COLLISION_ROW * COLLISION_ROWS)
        launch_rows = x3[launches:launches + christie_bank.LAUNCH_ROW * LAUNCH_ROWS]
        throw_cam_rows = pointed(throw_cams + 4 * CHRISTIE, christie_tables.THROW_CAMERA_ROW3 * THROW_CAMERA_ROWS)
        if (sha256(table) == REACTIONS and sha256(body) == BODY and sha256(link_table) == LINKS
                and sha256(rows) == COLLISIONS and sha256(launch_rows) == LAUNCHES
                and sha256(throw_cam_rows) == THROW_CAMERAS):
            cam_tables = [struct.unpack_from("<I", x3, cam_desc + 4 + 8 * t)[0] for t in range(5)]
            cmd_pages_ptr = struct.unpack_from("<I", x3, cmd_pages + 4 * CHRISTIE)[0]
            cmd_counts_ptr = struct.unpack_from("<I", x3, cmd_pages + 0x68 + 4 * CHRISTIE)[0]
            helena_cam_ptr = struct.unpack_from("<I", x3, throw_cams + 4 * 7)[0]
            helena_cam_row = b""
            p = helena_cam_ptr
            while p + christie_tables.THROW_CAMERA_ROW3 <= len(x3):
                st, mv = struct.unpack_from("<HH", x3, p)
                if st >= 2:
                    break
                if mv == christie_tables.HELENA_TAG_THROW[0][0]:
                    helena_cam_row = x3[p:p + christie_tables.THROW_CAMERA_ROW3]
                    break
                p += christie_tables.THROW_CAMERA_ROW3
            christie_bank.need(len(helena_cam_row) == christie_tables.THROW_CAMERA_ROW3,
                               "missing Helena Christie tag throw camera row")
            return (table, body, link_table, rows, [pointed(cam_tables[0] + 4 * script, 0x100) for script in CAMERAS3],
                    launch_rows, throw_cam_rows, helena_cam_row, cam_tables, cont_subs, sit_tables,
                    (cmd_pages_ptr, cmd_counts_ptr), cmd_pages - DOA3_TABLES[0][-1])
    raise ValueError(
        "the executable is not Dead or Alive 3's Japan (3.1) or Europe (3.2) release "
        "(USA 3.0 is not supported for playable Christie)"
    )


def doa4_files(doa4):
    """Christie's BIN and main MOT from a Dead or Alive 4 disc."""
    out = []
    for archive_path, name, size, digest in DOA4_FILES:
        data = Afs(doa4, archive_path).named(name)
        if len(data) != size or sha256(data) != digest:
            raise ValueError(f"{archive_path}/{name} does not match Dead or Alive 4's Christie files")
        out.append(data)
    return out


def convert(doa3, doa2u, doa4=None):
    """{file name: bytes} of Christie's folder, from the two discs (and optional DOA4)."""
    x2 = image(doa2u.read("DOA2.xbe"))
    archives = [Afs(doa2u, path) for path in ARCHIVES]

    def entry(file_id):
        archive, index = x2[FILE_TABLE + 4 * file_id], struct.unpack_from("<H", x2, FILE_TABLE + 4 * file_id + 2)[0]
        return archives[archive], index

    x3 = image(doa3.read("default.xbe"))
    (table3, body, links, collisions, cameras3, launches3, throw_cam_rows, helena_cam_row,
     cam_tables, cont_subs, sit_tables, cmd_ptrs, delta) = doa3_tables(x3)
    loadfile = Afs(doa3, "loadfile.afs")
    shared, mots2 = [], []
    for character in SHARED:                # the same fighter's BIN has the same name in both games
        ids = struct.unpack_from("<2H", x2, struct.unpack_from("<I", x2, FILE_LISTS + 8 * character)[0])
        archive, index = entry(ids[0])
        shared.append((loadfile.named(archive.names[index]), archive.read(index)))
        archive, index = entry(ids[1])
        mots2.append(archive.read(index))
    bin3, mot3, m_mot, c_mot = (loadfile.matching(size, digest) for size, digest in DOA3_FILES)
    tables = christie_bank.Tables(x2, table3, shared, HITOMI, launches3)
    # DOA3 bank ids by stat (0x302c2c) and file indices (0x2d3e30).
    # Append only partner voice cues (>= 0x1000) to voice_go.wva so common SFX
    # never land in 0x1800..0x18ff and choke active fighter voices.
    banks = {christie_bank.u16(x3, 0x302c2c + delta + 2 * i) >> 8:
             christie_bank.u16(x3, 0x2d3e30 + delta + 4 * i) for i in range(19)}
    sounds = loadfile.named("voice_go.wva")
    first_sound = christie_bank.u32(sounds, 0)
    base = loadfile.names.index("voice_go.wva") - banks[christie_bank.OWN_BANK3]
    for cue in EXTRA_VOICE_CUES:
        christie_bank.need(cue >= 0x1000, f"non-voice cue {cue:#x} cannot be placed in voice bank")
    sounds = christie_tables.extra_sounds(sounds, [(loadfile.read(base + banks[cue >> 8]), cue & 255)
                                                   for cue in EXTRA_VOICE_CUES])
    tables.sounds.update(COMMON_SOUND_OVERRIDES)
    tables.sounds.update({cue: christie_bank.OWN_BANK << 8 | (first_sound + i)
                          for i, cue in enumerate(EXTRA_VOICE_CUES)})
    bin2, mot2 = christie_bank.convert(
        tables, bin3, mot3, mots2, drop_commands=SIDESTEPS, hold_damage=HOLD_DAMAGE,
        tune_6fk=True, reaction_overrides=REACTION_OVERRIDES)
    files = [christie_ai.convert_ai(bin2, tables.notes, drop_moves=SIDESTEPS), mot2, m_mot, c_mot]
    for index in DOA3_COSTUMES:
        files += christie_model.convert(loadfile.read(index), loadfile.read(index + 1), body)
    row = INSTALLED
    while x2[row + 2] & 0xf0 == 0xa0 and x2[row + 1] == 0:
        if x2[row] == CHRISTIE:
            pair = [archive.read(index) for archive, index in map(entry, struct.unpack_from("<2I", x2, row + 4))]
            files += christie_model.convert(*pair, body)
        row += 20
    sprites = {group: archives[1].named(name) for group, name in SPRITE_FILES.items()}

    def sprite(sprite_id):
        """A sprite's whole texture and its rectangle."""
        group, index = sprite_id >> 16, sprite_id & 0xffff
        *rect, texture = struct.unpack_from("<4hH", x2, struct.unpack_from("<I", x2, SPRITE_RECTS + 4 * group)[0] + 12 * index)
        return christie_model.sprite_texture(sprites[group], texture), rect

    texture, rect = sprite(struct.unpack_from("<I", x2, SELECT_TEMPLATE + 20 * CHRISTIE_ROW + 4)[0])
    icon = christie_model.crop(texture, *rect)
    for table, fit in zip(FACE_TABLES, christie_model.FACE_FITS):   # the frame keeps its transparent rows
        frame, _ = sprite(struct.unpack_from("<I", x2, table + 4 * FRAME_DONOR)[0])
        files.append(struct.pack("<4096I", *christie_model.life_bar_face(icon, frame, fit)))
    files.append(christie_tables.throw_links(links, CHRISTIE))
    files.append(sounds)
    files.append(christie_tables.collision_rows(collisions))
    voices = Afs(doa3, "voice.afs")
    first = christie_bank.VOICE3 & 0x7fff
    lines = [voices.read(first + i) for i in range(christie_bank.VOICES)]
    lines.append(voices.read(christie_tables.HELENA_VOICE & 0x7fff))
    files.append(afs_archive(lines))
    starts = [struct.unpack_from("<2I", x2, CAMERA_SCRIPTS + 4 * script) for script in CAMERA_TEMPLATES]
    files.append(b"".join(camera_script(x2[start:end], script3) for (start, end), script3 in zip(starts, cameras3)))
    archive, index = entry(COMMON_MOTIONS)
    files.append(christie_bank.common_motions(bin2, archive.read(index), loadfile.named("comon.mot")))
    archive, index = entry(COMMON_SCRIPTS)
    files.append(christie_bank.common_scripts(bin2, archive.read(index), loadfile.named("anime_cm.bin")))
    files.append(christie_tables.throw_cameras(x3, throw_cam_rows, cam_tables))
    files.append(christie_tables.command_list(x3, *cmd_ptrs, sit_tables=sit_tables))
    files.append(tables.extra_launches)
    files.append(christie_tables.dummy_actions(x3, delta, CHRISTIE))
    files.append(christie_tables.pose_lists(x3, 0xa08 if delta else 0, CHRISTIE))
    files.append(christie_tables.rumble_rows(x2, zip(SHARED, (pair[1] for pair in shared)), bin2))
    helena = SHARED.index(7)
    helena3, helena2 = shared[helena]
    tag_ch = loadfile.matching(56856, RESULTS["tag_ch.mot"])
    tag_hc = loadfile.matching(57356, RESULTS["tag_hc.mot"])
    files.extend(christie_tables.helena_poses(helena2, mots2[helena], helena3, tag_hc, tables.lengths, tables.sounds))
    files.append(christie_tables.pose_subtitles(x3, cont_subs, CHRISTIE))
    files.append(christie_tables.win_cameras(x3, delta, CHRISTIE))
    files.append(tag_ch)
    files.append(tag_hc)
    files.append(christie_tables.throw_cameras(
        x3, helena_cam_row, cam_tables, move_map={christie_tables.HELENA_TAG_THROW[0][0]: christie_tables.HELENA_TAG_THROW_FIRST}))
    expected = dict(RESULTS)
    if doa4 is not None:
        bin4, mot4 = doa4_files(doa4)
        files[0], files[1], edges = christie_doa4.doa4_slope_throws(
            files[0], files[1], bin4, mot4, tables.lengths, CHRISTIE)
        files.append(edges)
        expected.update(RESULTS_DOA4)
        tables.notes["DOA4 slope throws"] = 2
    if [sha256(data) for data in files] != list(expected.values()):
        raise ValueError("the files did not convert to the tested ones; is this the built DOA2U disc?")
    return dict(zip(expected, files)), tables.notes


INSTALL_MARKER = ".installing"


def write_outputs(out_dir, files, remove_stale=()):
    """Stage all outputs beside out_dir, verify every destination is writable, then swap."""
    os.makedirs(out_dir, exist_ok=True)
    # Fail before replacing anything if an existing file (such as voice.afs) is locked by the runner.
    for name in (*files, *remove_stale):
        dst = os.path.join(out_dir, name)
        if os.path.isfile(dst):
            with open(dst, "r+b"):
                pass
    marker = os.path.join(out_dir, INSTALL_MARKER)
    marker_existed = os.path.exists(marker)
    staged = []
    backups = []
    try:
        for name, data in files.items():
            fd, tmp = tempfile.mkstemp(prefix=f".{name}.", suffix=".tmp", dir=out_dir)
            staged.append((name, tmp, os.path.join(out_dir, name)))
            with os.fdopen(fd, "wb") as file:
                file.write(data)
        with open(marker, "wb") as file:
            file.flush()
        for name, tmp, dst in staged:
            bak = None
            if os.path.exists(dst):
                fd, bak = tempfile.mkstemp(prefix=f".{name}.", suffix=".bak", dir=out_dir)
                os.close(fd)
                try:
                    os.replace(dst, bak)
                except OSError:
                    try:
                        os.remove(bak)
                    except OSError:
                        pass
                    raise
                backups.append((dst, bak))
            os.replace(tmp, dst)
            if bak is None:
                backups.append((dst, None))
        for name in remove_stale:
            if name in files:
                continue
            stale = os.path.join(out_dir, name)
            if os.path.isfile(stale):
                fd, bak = tempfile.mkstemp(prefix=f".{name}.", suffix=".bak", dir=out_dir)
                os.close(fd)
                try:
                    os.replace(stale, bak)
                except OSError:
                    try:
                        os.remove(bak)
                    except OSError:
                        pass
                    raise
                backups.append((stale, bak))
        os.remove(marker)
    except OSError:
        rollback_ok = True
        for dst, bak in reversed(backups):
            if bak is not None:
                try:
                    os.replace(bak, dst)
                except OSError:
                    rollback_ok = False
            elif os.path.exists(dst):
                try:
                    os.remove(dst)
                except OSError:
                    rollback_ok = False
        for _name, tmp, _dst in staged:
            if os.path.exists(tmp):
                try:
                    os.remove(tmp)
                except OSError:
                    pass
        if rollback_ok and not marker_existed and os.path.exists(marker):
            try:
                os.remove(marker)
            except OSError:
                pass
        raise
    for _dst, bak in backups:
        if bak is not None and os.path.exists(bak):
            try:
                os.remove(bak)
            except OSError:
                pass


def _is_install_christie_out(out_path):
    target = os.path.normcase(os.path.realpath(out_path))
    install = os.path.normcase(os.path.realpath(os.path.join(ROOT, "private", "christie")))
    return target == install


def installed_identity(out_dir):
    """A text that changes each time an import replaces the Christie in out_dir, even with the same files."""
    try:
        with open(os.path.join(out_dir, "christie.bin"), "rb") as file:
            return f"{os.fstat(file.fileno()).st_mtime_ns}-{sha256(file.read())}"
    except FileNotFoundError:
        return "none"


def has_current_slope_throws(out_dir):
    """True when out_dir holds the DOA4 slope-throw files this version writes."""
    try:
        for name, digest in RESULTS_DOA4.items():
            with open(os.path.join(out_dir, name), "rb") as file:
                if sha256(file.read()) != digest:
                    return False
    except OSError:
        return False
    return True


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="your DOA3 ISO or extracted disc folder (Japan or Europe release)")
    parser.add_argument("doa4_pos", nargs="?", metavar="doa4",
                        help="optional DOA4 ISO or extracted disc folder for her slope throws")
    parser.add_argument("--doa4", help="optional DOA4 ISO or extracted disc folder for her slope throws")
    parser.add_argument("--disc", default=os.path.join(ROOT, "private", "play-disc"), help="the built DOA2U disc folder")
    parser.add_argument("--out", default=os.path.join(ROOT, "private", "christie"))
    # The installed_identity() a rebuild was decided for: an import that finished since then stays.
    parser.add_argument("--replacing", help=argparse.SUPPRESS)
    # A launcher refresh without the DOA4 disc: her installed slope throws stay if they are current.
    parser.add_argument("--keep-slope-throws", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args(argv)
    if args.doa4 is not None and args.doa4_pos is not None:
        parser.error("pass the DOA4 disc either as the second argument or with --doa4, not both")
    if _is_install_christie_out(args.out):
        from game_process import RUNNING_EXIT, refuse_if_running
        if refuse_if_running(ROOT):
            return RUNNING_EXIT
    doa4_source = args.doa4 if args.doa4 is not None else args.doa4_pos
    doa2u = Folder(args.disc)
    if doa2u.find("DOA2.xbe") is None:
        sys.exit(f"{args.disc} has no DOA2U disc; build the game first")
    try:
        doa3 = open_source(args.source)
    except (OSError, ValueError) as error:
        sys.exit(f"Cannot read {args.source}: {error}")
    doa4 = None
    if doa4_source is not None:
        try:
            doa4 = open_source(doa4_source)
        except (OSError, ValueError) as error:
            doa3.close()
            sys.exit(f"Cannot read {doa4_source}: {error}")
    try:
        files, notes = convert(doa3, doa2u, doa4)
    except (ValueError, KeyError, IndexError, struct.error) as error:   # a disc that is not the expected one
        sys.exit(f"Christie was not imported: {error if isinstance(error, ValueError) else repr(error)}")
    finally:
        doa3.close()
        if doa4 is not None:
            doa4.close()
    stale = ("continue.bin", "edges.bin") if doa4 is None else ("continue.bin",)
    try:
        if _is_install_christie_out(args.out):
            from game_process import RUNNING_EXIT, christie_install_lock, refuse_if_running
            with christie_install_lock(ROOT):
                if args.replacing not in (None, installed_identity(args.out)):
                    print("Christie changed while this rebuild was converting; kept the newer import.", flush=True)
                    return 0
                if refuse_if_running(ROOT):
                    return RUNNING_EXIT
                if args.keep_slope_throws and doa4 is None and has_current_slope_throws(args.out):
                    files = {name: data for name, data in files.items() if name not in RESULTS_DOA4}
                    stale = ("continue.bin",)
                write_outputs(args.out, files, remove_stale=stale)
        else:
            write_outputs(args.out, files, remove_stale=stale)
    except OSError as error:
        sys.exit(f"Cannot write {args.out} (close the game if it is running): {error}")
    # Remember the DOA3 disc so launch and --update can backfill its music and costumes.
    if _is_install_christie_out(args.out) and os.path.isfile(os.path.join(ROOT, "tools", "optional_discs.py")):
        import optional_discs

        try:
            if args.replacing is None:  # a rebuild reuses the saved disc, which the player may have skipped
                optional_discs.remember_discs(ROOT, {"doa3": os.path.realpath(args.source)})
            optional_discs.retry_doa4_imports(ROOT, ("christie-slopes",))
        except OSError as error:
            print(f"Warning: could not remember the DOA3 disc in private/launcher.json: {error}")
    print(f"Wrote Christie's {len(files)} files to {os.path.abspath(args.out)}: "
          f"{sum(name.endswith('.xpr') for name in files)} costumes; " +
          ", ".join(f"{count} {what}" for what, count in sorted(notes.items())))
    print("She is on Character Select at the end of the second row (Random moved below the first column).")
    return 0


if __name__ == "__main__":
    sys.exit(main())
