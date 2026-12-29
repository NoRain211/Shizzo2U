#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import the soundtrack of your own Dead or Alive 3, Dead or Alive 4, Dead or Alive Xtreme
Beach Volleyball or Dead or Alive Dimensions for the Jukebox.

The Jukebox (recomp-runtime/jukebox.c) plays DOA2U's own music from its disc
and any album this tool imports into jukebox/<album>/ (beside mods/): one ADX
file per track and tracks.txt, which lists each track's file, loop and name.

Give it the game's disc image (.iso), the folder it was extracted to, or the
music file itself:

- Dead or Alive 3 (Xbox): bgm.afs already holds ADX, the format DOA2U plays,
  with its own loop points, so the tracks are copied as they are.
- Dead or Alive Xtreme Beach Volleyball (Xbox): bgm.afs holds ADX too, in the
  order of the game's Sound Test, whose titles and artists name the tracks.
- Dead or Alive 4 (Xbox 360): SOUND/bgm_stream.xwb holds XMA. Each track is an
  intro and a loop (the cues in snd.afs's bgm sound bank say which); both are
  decoded and joined, then encoded as ADX with the loop in its header, by
  recomp_adx_encode from the game's build (the runtime's own encoder), or by
  ffmpeg before the game is built, with the loop in tracks.txt instead.
  Needs an ffmpeg with the xma1 decoder: on Windows this fetches one into
  tools/ffmpeg on first use when none is bundled or on PATH; otherwise give
  one with --ffmpeg.
- Dead or Alive Dimensions (Nintendo 3DS): a card image (.cci, .3ds) that is
  not encrypted, or its extracted RomFS. sound/bgm.ssw holds each track as a
  BCWAV (DSP-ADPCM) with its loop, which is decoded here and encoded as ADX by
  recomp_adx_encode, so the game must be built first.

Each disc's movies (opening, endings, logos) are Sofdec SFD files whose sound
is ADX as well: every SFD in its movie folders is taken out of it and added as
a track too. Given DOA2U's own disc, it adds the music of DOA2U's movies as the
DOA2U Movies album, and its DOA1 music (DOA1/Sound, listed by Doa1.xbe) as the
DOA1U album.

The game writes names.txt beside them ("file = name"), which players edit to
rename tracks; importing again keeps those names. Nothing this writes may be
committed.

    python tools/import_soundtrack.py "D:/Games/Dead or Alive 4.iso"
    python tools/import_soundtrack.py "D:/Games/Dead or Alive Xtreme Beach Volleyball.iso"
    python tools/import_soundtrack.py F:/DOA4U/extracted_ISO
    python tools/import_soundtrack.py --detect "D:/Games/Dead or Alive 3.iso"
"""
import argparse
import array
from concurrent.futures import ThreadPoolExecutor, as_completed
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import tempfile

from build_prerequisites import ffmpeg as fetch_ffmpeg, find_ffmpeg
from disc_source import (Ctr, Folder, MAGIC, PARTITIONS, SECTOR, Xdvdfs, detect, disc_root, open_source,
                         resolve_disc_file)
import optional_discs
import xbe_info
from xact import afs_table, cue_tracks, wave_bank, xma1_riff

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_OUT = os.path.join(ROOT, "jukebox")


def worker_count(cap=None):
    count = max(1, os.cpu_count() or 4)
    return min(count, cap) if cap else count


def iter_parallel(fn, items, max_workers, while_running=None):
    """Yields (item, fn(item)) in completion order; runs while_running() on the main thread
    while workers are active, cancelling pending work if anything raises."""
    if len(items) <= 1:
        for item in items:
            yield item, fn(item)
        if while_running is not None:
            while_running()
        return
    with ThreadPoolExecutor(max_workers=min(max_workers, len(items))) as pool:
        pending = {pool.submit(fn, item): item for item in items}
        try:
            if while_running is not None:
                while_running()
            for future in as_completed(pending):
                yield pending[future], future.result()
        except BaseException:
            for future in pending:
                future.cancel()
            raise


def run_tool(argv, **kwargs):
    """subprocess.run that names the program it could not start: Windows leaves the name out."""
    if sys.platform == "win32" and "creationflags" not in kwargs:
        kwargs["creationflags"] = subprocess.CREATE_NO_WINDOW
    try:
        return subprocess.run(argv, **kwargs)
    except FileNotFoundError as error:
        raise FileNotFoundError(error.errno, error.strerror, argv[0]) from None


# ---- Names --------------------------------------------------------------------

DOA4_FIGHTERS = {
    "alp": "Alpha-152", "aya": "Ayane", "bas": "Bass", "bay": "Bayman", "boy": "Eliot",
    "bra": "Brad Wong", "cri": "Christie", "ein": "Ein", "gen": "Gen Fu", "hak": "Kokoro",
    "hel": "Helena", "hyt": "Hayate", "jan": "Jann Lee", "kas": "Kasumi", "kor": "Hitomi",
    "lei": "Leifang", "leo": "Leon", "lis": "La Mariposa", "ryu": "Ryu Hayabusa",
    "spa": "Spartan-458", "tin": "Tina", "tng": "Tengu", "zac": "Zack",
}
DOA4_OTHER = {
    "select": "Character Select", "ups": "Character Select", "sparring": "Sparring",
    "shop": "Zack's Shop", "spa": "Spartan-458", "heli": "Helicopter", "market": "Market",
    "amazing": "Amazing", "eat": "Eat", "ringin": "Ringin'",
}
# The fighter codes the games' tables, cues and file names use. DOA1 shares them, with Raidou,
# and gy is the slot Leon took in DOA2: Bayman's in DOA1.
DOA3_CODES = {
    "ay": "Ayane", "ba": "Bass", "fa": "Gen Fu", "go": "Christie", "gy": "Leon", "hi": "Helena",
    "kl": "Zack", "km": "Ryu Hayabusa", "ko": "Hitomi", "ks": "Kasumi", "le": "Leifang", "lu": "Jann Lee",
    "ni": "Hayate", "sa": "Bayman", "su": "Brad Wong", "tn": "Tina",
}
DOA1_CODES = {**{code: DOA3_CODES[code] for code in ("ks", "lu", "le", "km", "fa", "kl", "tn")},
              "gy": "Bayman", "rd": "Raidou"}
DOA1_OTHER = {
    "sel": "Character Select", "name": "Name Entry", "cnt": "Continue", "clr": "Clear",
    "trng": "Training", "opmov": "Opening Movie", "edmov": "Ending Movie", "online": "Online",
}
DOA1_KINDS = {"sng": "", "lose": " (Lose)", "lose2": " (Lose 2)"}


def words_label(stem):
    """A name from a file's own words: its underscores and hyphens become spaces."""
    return " ".join(word.capitalize() for word in re.split(r"[_-]+", stem) if word)


def doa1u_name(file):
    """A track's name from its file: ks_sng is Kasumi's theme, ks_lose the one she loses to."""
    stem = os.path.splitext(os.path.basename(file))[0]
    code, _, kind = stem.partition("_")
    name = DOA1_CODES.get(code) or DOA1_OTHER.get(code)
    if name is None or (kind and kind not in DOA1_KINDS):
        return words_label(stem)
    return name + DOA1_KINDS.get(kind, "")


def movie_name(file):
    """A movie's name from its file: mv_<code> is that fighter's ending, else its own words."""
    stem = os.path.splitext(os.path.basename(file))[0]
    kind, _, code = stem.partition("_")
    if kind.lower() == "mv" and code in DOA3_CODES:
        return f"{DOA3_CODES[code]}'s Ending"
    return words_label(stem)


def doa4_name(cue):
    """A track's name from its cue: bgm_aya is Ayane, rmx_aya her remix, bgm_hel_doa2 Helena (DOA2)."""
    kind, _, rest = cue.partition("_")
    rest, _, game = rest.partition("_")
    name = DOA4_FIGHTERS.get(rest) if kind != "bgm" or rest not in DOA4_OTHER else None
    name = name or DOA4_OTHER.get(rest) or rest.replace("_", " ").title()
    if kind == "rmx":
        name += " (Remix)"
    if game:
        name += f" ({game.upper()})"
    return name


def group_name(cues):
    """One name for cues that play the same track: Kasumi / Alpha-152 (Remix); bgm_bas_doa2 is just Bass."""
    plain = [c for c in cues if c.count("_") == 1] or cues[:1]
    remix = all(c.startswith("rmx_") for c in plain)
    names = []
    for cue in plain:
        name = doa4_name(cue)
        name = name[:-len(" (Remix)")] if remix and name.endswith(" (Remix)") else name
        if name not in names:
            names.append(name)
    return " / ".join(names) + (" (Remix)" if remix else "")


# ---- Movies -------------------------------------------------------------------

_UNPACK_BE16 = struct.Struct(">H").unpack_from


def sfd_audio(data):
    """The ADX of a Sofdec movie's first audio stream (MPEG program stream 0xC0), or None."""
    out, i, n = bytearray(), 0, len(data)
    find, unpack_u16 = data.find, _UNPACK_BE16
    while i + 6 <= n:
        if data[i:i + 3] != b"\0\0\1":
            i = find(b"\0\0\1", i + 1)
            if i < 0:
                break
            continue
        sid = data[i + 3]
        if sid == 0xBA:  # pack header: MPEG-1 or MPEG-2
            i += 12 if data[i + 4] >> 4 == 2 else 14 + (data[i + 13] & 7)
            continue
        if sid == 0xB9:
            break
        if sid < 0xBB:
            i += 4
            continue
        body = i + 6
        end = body + unpack_u16(data, i + 4)[0]
        if sid == 0xC0:
            p = body
            while p < end and data[p] == 0xFF:
                p += 1
            if p < end and data[p] & 0xC0 == 0x40:
                p += 2
            if p < end and data[p] & 0xF0 == 0x20:
                p += 5
            elif p < end and data[p] & 0xF0 == 0x30:
                p += 10
            elif p < end and data[p] == 0x0F:
                p += 1
            out += data[p:end]
        i = end
    return bytes(out) if out[:2] == b"\x80\x00" and len(out) > 64 else None


def import_movies(source, folder, where, kept, tracks, seen=None, on_track=None):
    """Adds the music of each *.sfd movie in a folder on the disc as m_<movie>.adx. Skips repeats."""
    seen = set() if seen is None else seen
    files = [file for file in source.list(where) if file.lower().endswith(".sfd")]
    if not files:
        return seen

    def read_movie(file):
        return source.read(f"{where}/{file}" if where else file)

    def handle_movie(file, data):
        audio = sfd_audio(data) if data else None
        if audio is None:
            return
        key = (len(audio), hashlib.blake2b(audio, digest_size=16).digest())
        if key in seen:
            return
        seen.add(key)
        # Every name here goes into tracks.txt, which only takes [A-Za-z0-9_.-]: a movie file
        # named after the disc's own title must not abort the album after it was written.
        # Two movie names can sanitise to one file ("a b" and "a_b" both give m_a_b.adx), so
        # the later one takes a number rather than overwriting the earlier movie's music.
        base = "m_" + safe_cue(os.path.splitext(os.path.basename(file))[0].lower())
        name, repeat = base + ".adx", 2
        while any(track[0] == name for track in tracks):
            name, repeat = f"{base}_{repeat}.adx", repeat + 1
        target = os.path.join(folder, name)
        with open(target, "wb") as handle:
            handle.write(audio)
        tracks.append((name, -2, -2, kept.get(name, movie_name(file))))
        print(f"  {name}: {tracks[-1][3]}", flush=True)
        if on_track is not None:
            on_track(name, target, ["-2", "-2"])

    if len(files) == 1:
        handle_movie(files[0], read_movie(files[0]))
        return seen
    # Prefetch one movie ahead on a single I/O thread so disc reads overlap with sfd_audio().
    with ThreadPoolExecutor(max_workers=1) as reader:
        next_read = reader.submit(read_movie, files[0])
        for i, file in enumerate(files):
            data = next_read.result()
            if i + 1 < len(files):
                next_read = reader.submit(read_movie, files[i + 1])
            handle_movie(file, data)
    return seen


# Doa1.xbe's music table: a pointer per file in DOA1/Sound, in the game's order, ended by 0.
DOA1_TABLE = 0x2E02F8


def xbe_music(data, table):
    """The file names an XBE's music table points at, in its order."""
    base, sections = xbe_info.load(data)
    files = []
    for i in range(256):
        pointer, = struct.unpack("<I", xbe_info.read(data, sections, table + 4 * i, 4))
        if not pointer:
            break
        files.append(xbe_info.text(data, sections, pointer))
    return files


def import_doa1u(source, out, encoder=None):
    """DOA2U's disc's DOA1 music, copied (and levelled) as the DOA1U album."""
    executable = source.read("Doa1.xbe")
    try:
        files = xbe_music(executable, DOA1_TABLE) if executable else []
    except (ValueError, struct.error):
        files = []
    if not files:
        print("Doa1.xbe's music list was not found; the DOA1 album is left as it is.")
        return 0
    folder = os.path.join(out, "doa1u")
    os.makedirs(folder, exist_ok=True)
    kept = read_names(folder)
    tracks = []
    with AlbumLeveller(folder, encoder) as leveller:
        for name in files:
            if not re.fullmatch(r"[A-Za-z0-9_.-]+", name) or name in (".", ".."):
                continue
            data = source.read(f"DOA1/Sound/{name}")
            if not data or data[:2] != b"\x80\x00":
                continue
            target = os.path.join(folder, name)
            with open(target, "wb") as file:
                file.write(data)
            tracks.append((name, -1, -1, kept.get(name, doa1u_name(name))))
            leveller.submit(name, target)
        print(f"Dead or Alive Ultimate (DOA1): {len(tracks)} tracks in {folder}")
        leveller.finish("Dead or Alive Ultimate", tracks)
    return len(tracks)


def import_doa2u(source, out, encoder=None):
    """DOA2U's own disc: its DOA1 music as the DOA1U album, and its movies' music as the DOA2U
    Movies album (its bgm.afs the game reads itself)."""
    import_doa1u(source, out, encoder)
    folder = os.path.join(out, "doa2u-movies")
    os.makedirs(folder, exist_ok=True)
    kept = read_names(folder)
    tracks = []
    with AlbumLeveller(folder, encoder) as leveller:
        import_movies(source, folder, "DOA2", kept, tracks, on_track=leveller.submit)
        leveller.finish("Dead or Alive 2 Ultimate (Movies)", tracks)
    print(f"Dead or Alive 2 Ultimate movies: {len(tracks)} tracks in {folder}")
    return len(tracks)


# ---- Output -------------------------------------------------------------------

def begin_album_import(folder):
    """Hide an old track list before replacing files so cancellation leaves a retryable album."""
    current = Path(folder, "tracks.txt")
    if current.is_file():
        current.replace(current.with_name(".tracks.importing"))
    return read_names(folder, ".tracks.importing")


def read_names(folder, filename="tracks.txt"):
    """{file: name} from an earlier import's tracks.txt, so renamed tracks keep their names."""
    names = {}
    try:
        with open(os.path.join(folder, filename), encoding="utf-8") as file:
            for line in file:
                parts = line.rstrip("\r\n").split("\t")
                if len(parts) >= 4 and not line.startswith("#"):
                    names[parts[0]] = parts[3]
    except OSError:
        pass
    return names


def atomic_text(path, text):
    temporary = None
    try:
        with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n",
                                         dir=os.path.dirname(path), delete=False) as file:
            temporary = file.name
            file.write(text)
            file.flush()
            os.fsync(file.fileno())
        os.replace(temporary, path)
    finally:
        if temporary and os.path.exists(temporary):
            os.remove(temporary)


def record_text(text):
    return re.sub(r"[\t\r\n]", " ", text)


def safe_cue(cue):
    return re.sub(r"[^A-Za-z0-9_-]", "_", cue)[:48] or "track"


def track_name(name):
    """A track's file name as tracks.txt may say it: a bare name inside its album folder."""
    if name in (".", "..") or not re.fullmatch(r"[A-Za-z0-9_.-]+", name):
        raise ValueError(f"invalid track file name: {name!r}")
    return name


# DOA2U's own music plays at about -17 dBFS (RMS); DOA3's at about -23.5 and DOA4's at about -12.
LEVEL_DB = -17.0
LEVEL_MARK = f"#level\t{LEVEL_DB}\tloop"


def write_tracks(folder, title, tracks, level_mark=False):
    """tracks: [(file, loop start, loop end, name)] in samples. -1 loops at the ADX header's own
    points, or not at all if it has none; -2 never loops."""
    lines = [f"#title\t{record_text(title)}"]
    if level_mark:
        lines.append(LEVEL_MARK)
    lines.append("# file<TAB>loop start sample<TAB>loop end sample<TAB>name. -1: the file's own loop; -2: no loop.")
    for name, start, end, label in tracks:
        lines.append(f"{track_name(name)}\t{start}\t{end}\t{record_text(label)}")
    atomic_text(os.path.join(folder, "tracks.txt"), "\n".join(lines) + "\n")
    Path(folder, ".tracks.importing").unlink(missing_ok=True)


def swap_levelled(folder, scratch, track):
    """Puts a levelled scratch file in its track's place. One that cannot be keeps its scratch file
    for the next import to try again, and the rest go on. The scratch file sits beside its track,
    so this fails only on the folder or the track: open elsewhere (gone next time) or read-only
    (said again on every import until it is fixed)."""
    try:
        os.replace(scratch, track)
    except OSError as error:
        print(f"warning: {os.path.basename(folder)}: {os.path.basename(track)} is still unlevelled: the "
              f"levelled copy could not replace it ({error}). {os.path.basename(scratch)} stays beside it, "
              "and every import tries the swap again until it works.")


def track_loop(parts):
    """A row's loop fields as (start, end) samples, or None when they are not sample numbers."""
    if len(parts) < 4 or not re.fullmatch(r"-?\d+", parts[1]) or not re.fullmatch(r"-?\d+", parts[2]):
        return None
    return int(parts[1]), int(parts[2])


def has_explicit_loop(line):
    """Whether a tracks.txt row names the loop itself rather than the file's header."""
    loop = track_loop(line.split("\t"))
    return loop is not None and loop[0] >= 0


def album_track(folder, name):
    """The track a tracks.txt row names, or None when its name is not one (left alone, said once)."""
    try:
        return os.path.join(folder, track_name(name))
    except ValueError:
        print(f"warning: {os.path.basename(folder)}: {name!r} is not a track file name; "
            "its row is left as it is.")
        return None


def finish_swaps(folder, lines):
    """Finishes a swap a failed replace cut short: a levelled copy left beside its track."""
    for line in lines:
        parts = line.split("\t")
        if not line.startswith("#") and len(parts) >= 4:
            track = album_track(folder, parts[0])
            if track is not None and os.path.exists(track + ".level"):
                swap_levelled(folder, track + ".level", track)


def _run_level(encoder, args, track, scratch):
    return run_tool([encoder, "--level", str(LEVEL_DB), *args, track, scratch],
                    capture_output=True, text=True)


def _take_level_result(name, track, scratch, result, levelled):
    if result.returncode != 0:
        print(f"  {name}: not levelled ({result.stderr.strip()})")
        if os.path.exists(scratch):
            os.remove(scratch)
        return False
    levelled.append((scratch, track))
    print(f"  {name}: {result.stdout.strip()}", flush=True)
    return True


class AlbumLeveller:
    """Levels tracks into <track>.level scratch files in the background as they are extracted.
    Only when every submitted track succeeds does finish() mark tracks.txt and swap them in;
    a failure removes every scratch file and leaves the unlevelled tracks untouched."""

    def __init__(self, folder, encoder):
        self.folder, self.encoder = folder, encoder
        self.pool = ThreadPoolExecutor(max_workers=worker_count()) if encoder else None
        self.futures, self.scratches, self.committed = {}, [], False

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        if self.pool is not None:
            self.pool.shutdown(wait=True, cancel_futures=not self.committed)
        if not self.committed:
            for scratch in self.scratches:
                if os.path.exists(scratch):
                    os.remove(scratch)

    def submit(self, name, track, args=()):
        if self.pool is None:
            return
        scratch = track + ".level"
        self.scratches.append(scratch)
        self.futures[self.pool.submit(_run_level, self.encoder, list(args), track, scratch)] = (name, track, scratch)

    def finish(self, title, tracks, already_levelled=False):
        if not self.encoder:
            write_tracks(self.folder, title, tracks)
            level_album(self.folder, None)
            self.committed = True
            return 0
        levelled, failed = [], False
        try:
            for future in as_completed(self.futures):
                name, track, scratch = self.futures[future]
                if not _take_level_result(name, track, scratch, future.result(), levelled):
                    failed = True
        except BaseException:
            # Always write tracks.txt beside already-extracted tracks before propagating.
            write_tracks(self.folder, title, tracks, level_mark=already_levelled)
            raise
        if failed and not already_levelled:
            write_tracks(self.folder, title, tracks)
            print(f"{os.path.basename(self.folder)}: not every track was levelled; the album is as it was.")
            return len(levelled)
        write_tracks(self.folder, title, tracks, level_mark=bool(levelled) or already_levelled or not tracks)
        self.committed = True
        for scratch, track in levelled:
            swap_levelled(self.folder, scratch, track)
        if failed:
            print(f"{os.path.basename(self.folder)}: some movie tracks could not be levelled and stayed unlevelled.")
        return len(levelled)


def level_album(folder, encoder):
    """Brings each track of an album to LEVEL_DB with recomp_adx_encode --level, once: tracks.txt
    then says #level. Without the encoder (build the game first) it leaves them as they are.
    Every track is levelled into a scratch file beside it first, and only a run where they all
    succeeded replaces the tracks: a failure leaves the album exactly as it was, so a rerun levels
    the same input rather than levelling the tracks that worked a second time. Once they all
    succeeded, the #level mark is written first and the scratch files then replace the tracks: if
    a replace fails (a track open elsewhere), that track keeps its scratch file and a rerun
    swaps it in rather than levelling again. Returns how many tracks it levelled successfully.

    A row's own loop points go to the encoder too, and the row then reads -1 -1: the header holds
    that loop, frame-aligned. The game loops an assigned track from its ADX header, and a DOA4
    album ffmpeg encoded before the game was built has its loop only in tracks.txt, so levelling
    with that row is what puts the loop in the header and keeps long matches playing. The mark
    says loop for the same reason; an album the earlier mark levelled without one is levelled
    again only when a row still holds a loop to restore."""
    path = os.path.join(folder, "tracks.txt")
    try:
        with open(path, encoding="utf-8") as file:
            lines = file.read().splitlines()
    except OSError:
        return 0
    mark = LEVEL_MARK
    legacy = f"#level\t{LEVEL_DB}"
    if mark in lines:
        finish_swaps(folder, lines)
        return 0
    if legacy in lines and not any(has_explicit_loop(line) for line in lines if not line.startswith("#")):
        # Levelled before loops were kept, and no row holds a loop its file could have lost:
        # the new mark alone says so, without another lossy pass over every track.
        finish_swaps(folder, lines)
        lines[lines.index(legacy)] = mark
        atomic_text(path, "\n".join(lines) + "\n")
        return 0
    if not encoder:
        print(f"{os.path.basename(folder)}: build the game first to level its loudness with DOA2U's music.")
        return 0
    jobs, rows = [], 0
    for index, line in enumerate(lines):
        if line.startswith("#") or not line.strip():
            continue
        rows += 1
        parts = line.split("\t")
        if len(parts) < 4:
            continue
        track = album_track(folder, parts[0])
        if track is None:
            continue
        scratch = track + ".level"
        loop = track_loop(parts)
        if loop is None:
            print(f"  {parts[0]}: its loop points are not samples ({parts[1]!r} {parts[2]!r}); "
                "levelling with the loop in the file's header instead.")
        # -1 says the header has the loop, -2 no loop, and samples given win.
        args = [] if loop in (None, (-1, -1)) else [parts[1], parts[2]]
        jobs.append((index, parts, track, scratch, loop, args))
    levelled, failed, committed = [], False, False
    try:
        for job, result in iter_parallel(lambda j: _run_level(encoder, j[5], j[2], j[3]), jobs, worker_count()):
            index, parts, track, scratch, loop, _args = job
            if not _take_level_result(parts[0], track, scratch, result, levelled):
                failed = True
            elif loop is not None and loop[0] >= 0 and loop[1] > loop[0]:
                lines[index] = "\t".join([parts[0], "-1", "-1", *parts[3:]])
        if failed:
            print(f"{os.path.basename(folder)}: not every track was levelled; the album is as it was.")
            return len(levelled)
        if not levelled and rows:
            # Nothing could be levelled, so no mark: fix the rows and the next import tries again.
            print(f"{os.path.basename(folder)}: no track could be levelled; the album is as it was.")
            return 0
        lines = [line for line in lines if line != legacy]
        at = 1 if lines and lines[0].startswith("#title") else 0
        lines.insert(at, mark)
        atomic_text(path, "\n".join(lines) + "\n")
        committed = True  # from here a scratch file left behind is levelled audio a rerun swaps in
        for scratch, track in levelled:
            swap_levelled(folder, scratch, track)
        return len(levelled)
    finally:
        for _index, _parts, _track, scratch, _loop, _args in jobs:
            if not committed and os.path.exists(scratch):
                os.remove(scratch)


# bgm.afs's tracks in its order: the game's music table (0x2d4918 in the Japanese
# Default.xbe) names them, and the character table at 0x3034e0 says whose theme
# each character's is.
DOA3_NAMES = [
    "Kasumi", "Leon", "Gen Fu", "Zack", "Omega", "Leifang", "Jann Lee", "Tina", "Bass",
    "Ryu Hayabusa", "Ayane", "Helena", "Hayate", "Brad Wong", "Hitomi", "Christie", "Bayman",
    "Character Select", "Name Entry", "Training", "Tokyo Game Show Demo", "Short Jingle",
    "Amazing (Aerosmith)", "Home Tonight (Aerosmith)", "Nine Lives (Aerosmith)", "Staff Roll",
]


def import_afs_album(source, out, folder, names, title, encoder=None):
    """A disc's bgm.afs as the album in folder: its songs, then root's SFD movies' music."""
    data = source.read("bgm.afs")
    folder = os.path.join(out, folder)
    os.makedirs(folder, exist_ok=True)
    entries = afs_table(data)
    kept = begin_album_import(folder)
    tracks = []
    with AlbumLeveller(folder, encoder) as leveller:
        for i, (offset, length) in enumerate(entries):
            track = data[offset:offset + length]
            if length < 64 or track[:2] != b"\x80\x00":
                continue  # padding entries
            name = f"{i + 1:02d}.adx"
            target = os.path.join(folder, name)
            with open(target, "wb") as file:
                file.write(track)
            default = names[i] if i < len(names) else f"Track {i + 1:02d}"
            label = kept.get(name, default)
            if label == f"Track {i + 1:02d}":  # an earlier import's placeholder
                label = default
            tracks.append((name, -1, -1, label))
            leveller.submit(name, target)
        import_movies(source, folder, "", kept, tracks, on_track=leveller.submit)
        leveller.finish(title, tracks)
    print(f"{title}: {len(tracks)} tracks in {folder}")
    return len(tracks)


def import_doa3(source, out, encoder=None):
    return import_afs_album(source, out, "doa3", DOA3_NAMES, "Dead or Alive 3", encoder)


# bgm.afs's entries in its own order: the USA default.xbe's Sound Test table (0x2c5ee8)
# names each song's title and artist, and the archive's name table puts the same files
# in this order. The last four are the game's dance, volume and shop loops, named from
# their files.
DOAX_TRACKS = [
    "Give me a reason - Aswad",
    "If it don't fit - B*Witched",
    "Jesse hold on - B*Witched",
    "Move it like this - Baha Men",
    "Sweet and deadly - Big Mountain",
    "Fe real - Big Mountain",
    "Is this love - Bob Marley",
    "Come on over (All I want is you) - Christina Aguilera",
    "This is it - Innosense",
    "Lovin' you - Janet Kay",
    "How crazy are you? - Meja",
    "Pegaito - Olga Tanon",
    "Me gusta - Olga Tanon",
    "Turn it up - Raja-Nee",
    "Bitchism - Raja-Nee",
    "I want your girlfriend to be my girlfriend too - Reel Big Fish",
    "The kids don't like it - Reel Big Fish",
    "Do it - The Spice Girls",
    "Brazilian Sugar - George Duke",
    "Dance VHT",
    "Dance VTN",
    "Vol Balance S",
    "Bgm Shop0",
]


def import_doax(source, out, encoder=None):
    """Dead or Alive Xtreme Beach Volleyball's bgm.afs as the DOAXBV album, and root's SFD
    movies' music beside it."""
    return import_afs_album(source, out, "doaxbv", DOAX_TRACKS, "Dead or Alive Xtreme Beach Volleyball",
        encoder)


# ffmpeg's XMA decoder starts every wave 448 samples late and pads its end to
# a whole 512-sample frame; the wave bank gives each wave's own length.
XMA_DELAY = 448


def decode(ffmpeg, raw, channels, rate, samples, target=None):
    """XMA to 16-bit stereo PCM at the wave's own rate, exactly the wave's samples long."""
    result = run_tool(
        [ffmpeg, "-v", "error", "-f", "wav", "-i", "pipe:0", "-f", "s16le",
         "-ac", "2", "-ar", str(rate), "-threads", "1", "pipe:1"],
        input=xma1_riff(raw, channels, rate),
        stdout=subprocess.PIPE,
        check=True,
    )
    pcm = result.stdout[XMA_DELAY * 4:(XMA_DELAY + samples) * 4]
    if len(pcm) < samples * 4:
        pcm += bytes(samples * 4 - len(pcm))
    return pcm


def wav_bytes(parts, rate):
    """16-bit stereo PCM chunk(s) as RIFF WAVE bytes with a single allocation."""
    pcm_len = sum(len(part) for part in parts)
    fmt = struct.pack("<HHIIHH", 1, 2, rate, rate * 4, 4, 16)
    head = (b"RIFF" + struct.pack("<I", 36 + pcm_len) + b"WAVEfmt " +
            struct.pack("<I", 16) + fmt + b"data" + struct.pack("<I", pcm_len))
    return b"".join((head, *parts))


def find_encoder(given):
    """recomp_adx_encode from the game's build (Launcher.exe builds it), or None."""
    if given:
        return given
    for folder in ("build/recomp-program-mingw", "build/recomp-program"):
        for name in ("recomp_adx_encode.exe", "recomp_adx_encode"):
            path = os.path.join(ROOT, folder, name)
            if os.path.isfile(path):
                return path
    return None


def resolve_ffmpeg(given=None):
    """The ffmpeg with the xma1 decoder DOA4 needs, fetching it (Windows) when none is found."""
    tool = given or find_ffmpeg(ROOT) or fetch_ffmpeg(ROOT)
    try:
        check = run_tool([tool, "-hide_banner", "-decoders"], check=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    except subprocess.CalledProcessError as error:  # a broken ffmpeg is reported, not a traceback
        raise ValueError(f"{tool} could not list its decoders (exit {error.returncode})") from error
    except FileNotFoundError:
        raise  # main names the missing ffmpeg itself
    except OSError as error:  # not executable, or not a program for this machine
        raise ValueError(f"{tool} could not be run: {error.strerror or error}") from error
    if not re.search(r"\bxma1\b", check.stdout):
        raise ValueError("FFmpeg lacks the XMA decoder required by DOA4")
    return tool


def find_doa4_sound_bank(source):
    """The bgm_stream sound bank from snd.afs, reading only its table and entry headers when possible."""
    if isinstance(source, (Xdvdfs, Folder)):
        found = source.find("snd.afs")
        if found is None:
            raise ValueError("not an AFS archive")
        afs_size = found[1]
        head = source.read_at("snd.afs", 0, 8)
        if not head or head[:3] != b"AFS" or len(head) < 8:
            raise ValueError("not an AFS archive")
        count = struct.unpack_from("<I", head, 4)[0]
        if count > 65536 or 8 + 8 * count > afs_size:
            raise ValueError(f"AFS archive lists {count} files but is only {afs_size} bytes")
        table_bytes = source.read_at("snd.afs", 8, 8 * count)
        for offset, length in afs_table(head + (table_bytes or b"")):
            if length < 0x10 or offset + length > afs_size:
                continue
            probe = source.read_at("snd.afs", offset, min(length, 0x100))
            if probe and probe[:4] == b"KBDS" and b"bgm_stream" in probe:
                return source.read_at("snd.afs", offset, length)
        return None
    afs = source.read("snd.afs")
    for offset, length in afs_table(afs):
        entry = afs[offset:offset + length]
        if entry[:4] == b"KBDS" and b"bgm_stream" in entry[:0x100]:
            return entry
    return None


def encode_command(encoder, pcm, loop, target):
    """The encoder's arguments for one track. An audible stream is levelled in the same pass; a silent
    one is written as it is, since the encoder refuses to level silence. `pcm` holds the stream's chunks
    and `loop` its (start, end) samples, or None."""
    if any(any(chunk) for chunk in pcm):
        points = [str(loop[0]), str(loop[1])] if loop is not None else ["-2", "-2"]
        return [encoder, "--level", str(LEVEL_DB), *points, "-", target]
    if loop is None:
        return [encoder, "-", target]
    return [encoder, str(loop[0]), str(loop[1]), "-", target]


def import_doa4(source, out, ffmpeg, encoder=None):
    sounds = find_doa4_sound_bank(source)
    if sounds is None:
        raise SystemExit("snd.afs has no bgm_stream sound bank; is this Dead or Alive 4?")
    bank_data = source.read("SOUND/bgm_stream.xwb")
    waves = wave_bank(bank_data)
    folder = os.path.join(out, "doa4")
    os.makedirs(folder, exist_ok=True)
    groups = {}  # (intro, loop) -> its cues, in bank order: rmx_kas and rmx_alp are one remix
    for cue, intro, loop, _complex in cue_tracks(sounds):
        if any(w is not None for w in (intro, loop)) and all(w is None or 0 <= w < len(waves) for w in (intro, loop)):
            groups.setdefault((intro, loop), []).append(cue)
    # Themes first by name, then the rest, then the remixes.
    order = sorted(groups.items(), key=lambda g: (g[1][0].startswith("rmx_"),
        (g[1][0].split("_") + [""])[1] not in DOA4_FIGHTERS, group_name(g[1])))
    if not encoder:
        print("recomp_adx_encode is not built yet (build the game first); encoding with ffmpeg instead.")

    def encode_track(spec):
        slot, intro, loop, name, label = spec
        parts = [w for w in (intro, loop) if w is not None]
        pcm, rate = [], waves[parts[0]][3]
        for w in parts:
            offset, length, channels, _, samples = waves[w]
            pcm.append(decode(ffmpeg, bank_data[offset:offset + length], channels, rate, samples))
        frames = [len(p) // 4 for p in pcm]
        start, end = (frames[0], frames[0] + frames[1]) if loop is not None else (-2, -2)
        target = os.path.join(folder, name)
        if encoder:
            # Single pass: level and encode with the loop in the ADX header, avoiding a second ADX pass.
            run_tool(encode_command(encoder, pcm, (start, end) if loop is not None else None, target),
                     input=wav_bytes(pcm, rate), stdout=subprocess.PIPE, check=True)
            if loop is not None:
                start = end = -1
        else:
            run_tool([ffmpeg, "-v", "error", "-y", "-f", "s16le", "-ac", "2", "-ar", str(rate),
                      "-i", "pipe:0", "-c:a", "adpcm_adx", "-f", "adx", "-threads", "1", target],
                     input=b"".join(pcm), check=True, stderr=subprocess.DEVNULL)
        return slot, (name, start, end, label)

    kept = begin_album_import(folder)
    specs = [(slot, intro, loop, name := f"{slot + 1:02d}_{safe_cue(cues[0])}.adx", kept.get(name, group_name(cues)))
             for slot, ((intro, loop), cues) in enumerate(order)]
    bgm_tracks = [None] * len(specs)
    movie_tracks = []
    with AlbumLeveller(folder, encoder) as leveller:
        def extract_movies():
            import_movies(source, folder, "movie", kept, movie_tracks,
                          on_track=leveller.submit if encoder else None)
        for _spec, (slot, track) in iter_parallel(encode_track, specs, worker_count(8), extract_movies):
            bgm_tracks[slot] = track
            print(f"  {track[0]}: {track[3]}", flush=True)
        tracks = bgm_tracks + movie_tracks
        leveller.finish("Dead or Alive 4", tracks, already_levelled=bool(bgm_tracks))
    print(f"Dead or Alive 4: {len(tracks)} tracks in {folder}")
    return len(tracks)


# sound/bgm.ssw's streams in its own order. The game names none of them: these are the names
# its rips go by, which list the bank in this order with these lengths.
DOAD_TRACKS = [
    "Alpha-152", "Tehu Tehu ~Dimensions Remix~", "YES or YES ~Dimensions Remix~", "Knifepoint", "Cracker",
    "Chapter Intro", "Monster", "Vigaku", "Successor", "Ending Theme", "Wired",
    "Break the Age ~Dimensions Remix~", "Karma", "Reincarnate", "Blood Tie ~Dimensions Cut~",
    "Turn on the Lights", "Natural High ~Dimensions Remix~", "Hitohira ~Dimensions Remix~",
    "Kasumi Alpha Theme", "Ketsui no Toki", "Moonlit Lady", "Grand Style ~Dimensions Remix~", "Red Moon",
    "Tribal Beats", "DEAD OR ALIVE", "Vs. Ridley (Metroid Other M)", "The Shooted ~Dimensions Remix~",
    "Look Ahead", "Shiden Theme", "D.O.A. ~Dimensions Remix~", "Jintsuriki",
    "You Are Under My Control ~Dimensions Remix~", "Dimensions Training", "B-Boy no B ~Dimensions Remix~",
    "Chapter 4 Ending (English)", "Chapter 4 Ending (Japanese)",
]


def xws_streams(data):
    """A Team Ninja XWSFILE's wave bank as [(offset, size)]: its MSFBANK chunk counts the streams,
    then lists their offsets in it and their sizes."""
    if data[:8] != b"XWSFILE\0":
        raise ValueError("bgm.ssw is not an XWSFILE sound bank")
    bank = data.find(b"MSFBANK\0")
    if bank < 0:
        raise ValueError("bgm.ssw has no wave bank")
    if bank + 0x30 > len(data):
        raise ValueError("bgm.ssw has a truncated wave bank")
    count = struct.unpack_from("<I", data, bank + 0x14)[0]
    if not count or count > (len(data) - bank - 0x30) // 8:
        raise ValueError("bgm.ssw has an invalid stream count")
    offsets = struct.unpack_from(f"<{count}I", data, bank + 0x30)
    sizes = struct.unpack_from(f"<{count}I", data, bank + 0x30 + 4 * count)
    streams = [(bank + offset, size) for offset, size in zip(offsets, sizes)]
    if any(offset + size > len(data) for offset, size in streams):
        raise ValueError("bgm.ssw's wave bank runs past its end")
    return streams


def cwav_pcm(data):
    """A BCWAV's DSP-ADPCM as (16-bit stereo PCM bytes, rate, loop start, frames, looped). Each
    channel's 8-byte frames hold a predictor and scale, then 14 samples of 4 bits.
    shortcut: about a minute and a half of Python for Dimensions' 78 minutes; decode in
    recomp_adx_encode if the wait matters."""
    if data[:4] != b"CWAV":
        raise ValueError("a stream of bgm.ssw is not a BCWAV")
    try:
        info, block = struct.unpack_from("<I", data, 0x18)[0], struct.unpack_from("<I", data, 0x24)[0]
        encoding, looped, _, rate, loop_start, frames = struct.unpack_from("<BBHIII", data, info + 8)
        table = info + 0x1C
        channels = struct.unpack_from("<I", data, table)[0]
    except struct.error as error:
        raise ValueError("a stream of bgm.ssw is truncated") from error
    if encoding != 2 or channels not in (1, 2):
        raise ValueError("a stream of bgm.ssw is not DSP-ADPCM in one or two channels")
    rem = frames % 14
    need = (frames // 14) * 8 + (1 + (rem + 1) // 2 if rem else 0)
    sources = []
    try:
        for channel in range(channels):
            channel_info = table + struct.unpack_from("<I", data, table + 8 + 8 * channel)[0]
            at = block + 8 + struct.unpack_from("<I", data, channel_info + 4)[0]
            adpcm = channel_info + struct.unpack_from("<I", data, channel_info + 12)[0]
            coefficients = struct.unpack_from("<16h", data, adpcm)
            old, older = struct.unpack_from("<hh", data, adpcm + 0x22)  # the two samples before the first
            if at + need > len(data):
                raise ValueError("a stream of bgm.ssw is truncated")
            sources.append((at, coefficients, old, older))
    except struct.error as error:
        raise ValueError("a stream of bgm.ssw is truncated") from error
    out = array.array("h", bytes(4 * frames))
    for channel, (at, coefficients, old, older) in enumerate(sources):
        i, left = channel, frames
        while left > 0:
            head = data[at]
            if head >> 4 >= 8:
                raise ValueError("a stream of bgm.ssw has an invalid ADPCM predictor")
            scale, first, second = 1 << (head & 15), coefficients[(head >> 4) * 2], coefficients[(head >> 4) * 2 + 1]
            for byte in data[at + 1:at + 8]:
                for nibble in (byte >> 4, byte & 15):
                    if left == 0:
                        break
                    sample = ((nibble - 16 if nibble >= 8 else nibble) * scale << 11) + first * old + second * older + 1024 >> 11
                    sample = 32767 if sample > 32767 else -32768 if sample < -32768 else sample
                    out[i] = sample
                    older, old = old, sample
                    i += 2
                    left -= 1
            at += 8
    if channels == 1:
        out[1::2] = out[0::2]
    if sys.byteorder == "big":
        out.byteswap()
    return out.tobytes(), rate, loop_start, frames, bool(looped)


def import_doad(source, out, encoder=None):
    """Dead or Alive Dimensions' sound/bgm.ssw as the DOAD album."""
    if not encoder:
        raise SystemExit("recomp_adx_encode is not built yet: build the game first, then import "
                         "Dead or Alive Dimensions.")
    bank = source.read("sound/bgm.ssw")
    streams = xws_streams(bank)
    folder = os.path.join(out, "doad")
    os.makedirs(folder, exist_ok=True)
    kept = begin_album_import(folder)

    def encode_track(slot):
        offset, size = streams[slot]
        pcm, rate, loop_start, frames, looped = cwav_pcm(bank[offset:offset + size])
        name = f"{slot + 1:02d}.adx"
        # Levelled and encoded in one pass, with the loop in the ADX header.
        loop = (loop_start, frames) if looped else None
        run_tool(encode_command(encoder, [pcm], loop, os.path.join(folder, name)),
                 input=wav_bytes([pcm], rate), stdout=subprocess.PIPE, check=True)
        loop_field = -1 if looped else -2
        return name, loop_field, loop_field, kept.get(name, DOAD_TRACKS[slot] if slot < len(DOAD_TRACKS) else f"Track {slot + 1:02d}")

    tracks = [None] * len(streams)
    for slot, track in iter_parallel(encode_track, range(len(streams)), worker_count(8)):
        tracks[slot] = track
        print(f"  {track[0]}: {track[3]}", flush=True)
    write_tracks(folder, "Dead or Alive Dimensions", tracks, level_mark=True)
    print(f"Dead or Alive Dimensions: {len(tracks)} tracks in {folder}")
    return len(tracks)


FFMPEG_MISSING = "ffmpeg was not found. Install one with the xma1 decoder, or pass --ffmpeg."


def missing_message(error, ffmpeg):
    """A FileNotFoundError's message: ffmpeg only when ffmpeg is what is missing, else its path."""
    path = error.filename or ""
    if not path:
        return str(error)
    if ffmpeg and os.path.normcase(os.path.abspath(path)) == os.path.normcase(os.path.abspath(ffmpeg)):
        return FFMPEG_MISSING
    return f"{path} was not found."


def _is_install_jukebox_out(out_path):
    target = os.path.normcase(os.path.realpath(out_path))
    candidates = (
        os.path.normcase(os.path.realpath(os.path.join(ROOT, "jukebox"))),
        os.path.normcase(os.path.realpath(os.path.join(ROOT, "private", "jukebox"))),
    )
    return target in candidates


_LOOSE_SOUND_BANK_NAMES = ("bgm.afs", "bgm_stream.xwb", "snd.afs")


def _is_disc_or_folder_source(path):
    """Whether the source is a disc image or extracted folder, not a loose sound bank file."""
    candidate = Path(path)
    if candidate.is_dir():
        return True
    return candidate.is_file() and candidate.name.lower() not in _LOOSE_SOUND_BANK_NAMES


def _doaxbv_disc_path(path):
    """The DOAXBV disc path run_game.py's swimsuit switch accepts, or None."""
    candidate = Path(path)
    if candidate.is_file() and candidate.name.lower() not in _LOOSE_SOUND_BANK_NAMES:
        return candidate
    return candidate if optional_discs._is_doaxbv_folder(candidate) else None


# The launchers look for this line, then show the saved choice instead of turning Hit Voices on.
HIT_VOICES_KEPT = "Kept the Hit Voices setting saved during the import."


def _doa4_mods_label(costumes, slopes):
    if costumes and slopes:
        return "DOA4 costumes and slope throws"
    return "DOA4 costumes" if costumes else "DOA4 slope throws"


def _save_doa4_disc(root, disc_path, *, replace):
    """Save the DOA4 disc Play finishes costumes and slope throws from.

    Without replace, a usable disc saved earlier stays: its import may have left Play that work."""
    if optional_discs.remembered_discs(root, needed=("doa4",)):
        if not replace:
            return
        try:
            optional_discs.validate_disc("doa4", disc_path)
        except ValueError:  # Play could not use it either
            return
    optional_discs.remember_discs(root, {"doa4": disc_path})


def _settings_stamp(root):
    """Changes on every save of private/launcher.json, even one that keeps Hit Voices Off."""
    try:
        info = (Path(root) / "private" / "launcher.json").stat()
    except OSError:
        return None
    return info.st_mtime_ns, info.st_size


def _has_christie_doa3_source(root):
    if optional_discs._saved_christie_doa3(root) is not None:
        return True
    queued = optional_discs._queued_extras(root).get("doa3")
    return bool(queued and optional_discs.probe_disc(queued) == "doa3"
                and optional_discs._doa3_supports_christie(Path(queued)))


def _sync_doa4_stages(source_path, *, refresh=False):
    """Import the stages of a DOA4 disc added via the launcher or Jukebox. Play does it when this cannot."""
    missing = not optional_discs._has_doa4_stages(ROOT)
    if not missing and not (refresh and optional_discs._doa4_stages_available(ROOT)):
        return
    print("Importing DOA4 stages...", flush=True)
    try:
        code = optional_discs._import_doa4_stages(ROOT, Path(source_path).resolve(), subprocess.call)
    except OSError as error:
        code = error
    if code == 0:
        print("DOA4 stages imported.", flush=True)
    elif code == optional_discs.RUNNING_EXIT:
        print("DOA4 stages are imported when the game next starts." if missing
              else "Kept the existing DOA4 stages.", flush=True)
    else:
        print(f"Warning: DOA4 stages import failed ({code}).", flush=True)


def _sync_doa4(source_path, settings_before, *, refresh=False, ffmpeg_error=None):
    """Import a DOA4 disc added via the launcher or Jukebox: its voices, costumes and Christie slope throws.

    settings_before is the _settings_stamp from before the album import: a later save is the player's."""
    root = Path(ROOT)
    disc_path = Path(source_path).resolve()
    queued_before = optional_discs._queued_extras(root).get("doa4")
    player_saved = _settings_stamp(root) != settings_before
    _save_doa4_disc(root, disc_path, replace=False)
    settings_before = _settings_stamp(root)  # the line above may have saved too

    voices_were_present = optional_discs._has_doa4_voices(root)
    if ffmpeg_error is not None:
        print(f"Warning: DOA4 soundtrack and hit voices need FFmpeg ({ffmpeg_error}).", flush=True)
    elif not refresh and voices_were_present:
        if player_saved:
            print(HIT_VOICES_KEPT, flush=True)
    else:
        print("Importing DOA4 hit voices...", flush=True)
        try:
            code = optional_discs._import_doa4_voices(root, disc_path, subprocess.call, enable_voices=False)
            if code == 0:
                if player_saved or _settings_stamp(root) != settings_before:
                    print(HIT_VOICES_KEPT, flush=True)
                elif not voices_were_present:
                    optional_discs.enable_hit_voices(root)
            elif player_saved or _settings_stamp(root) != settings_before:
                print(HIT_VOICES_KEPT, flush=True)
        except OSError as error:
            if player_saved or _settings_stamp(root) != settings_before:
                print(HIT_VOICES_KEPT, flush=True)
            print(f"Warning: DOA4 hit voices import failed ({error}); soundtrack was still imported.", flush=True)
        else:
            if code == 0:
                print("DOA4 hit voices refreshed." if voices_were_present else "DOA4 hit voices imported.", flush=True)
            else:
                print(f"Warning: DOA4 hit voices import exited with {code}; "
                      "soundtrack was still imported.", flush=True)

    costumes_needed = (optional_discs._doa4_costumes_available(root)
                       and (refresh or not optional_discs._has_doa4_costumes(root)))
    slopes_needed = (
        not optional_discs._has_christie_slope_throws(root)
        or (refresh and optional_discs._christie_available(root) and optional_discs._has_christie_core(root))
    )
    if not costumes_needed and not slopes_needed:
        if ffmpeg_error is not None:
            raise SystemExit(ffmpeg_error)
        _save_doa4_disc(root, disc_path, replace=True)
        return
    label = _doa4_mods_label(costumes_needed, slopes_needed)
    try:
        import game_process
    except ImportError as error:
        if ffmpeg_error is not None:
            raise SystemExit(ffmpeg_error)
        print(f"Warning: {label} could not check if the game is running ({error}); "
              "soundtrack was still imported.", flush=True)
        return
    if game_process.game_running(root):
        _save_doa4_disc(root, disc_path, replace=True)
        deferred_slopes = slopes_needed
        if (refresh and slopes_needed and optional_discs._has_christie_slope_throws(root)
                and not _has_christie_doa3_source(root)):
            deferred_slopes = False
            print("Kept the existing Christie DOA4 slope throws "
                  "(refreshing them needs a DOA3 Japan 3.1 or Europe 3.2 disc).", flush=True)
        if not costumes_needed and not deferred_slopes:
            if ffmpeg_error is not None:
                raise SystemExit(ffmpeg_error)
            return
        deferred_label = _doa4_mods_label(costumes_needed, deferred_slopes)
        queued_ok = False
        if refresh:
            try:
                optional_discs.queue_extras(root, disc_path)
                queued_ok = True
            except (OSError, ValueError):
                queued_ok = False
        can_restart = (queued_ok if refresh
                       else optional_discs.remembered_discs(root, needed=("doa4",)).get("doa4") == disc_path)
        if can_restart:
            if ffmpeg_error is None:
                print(f"DOA4 soundtrack imported; restart the game to load {deferred_label}.", flush=True)
            else:
                print(f"Restart the game to load {deferred_label}.", flush=True)
        else:
            print(f"Warning: {deferred_label} cannot use the saved disc on restart. "
                  "Import the disc again with the game closed.", flush=True)
        if ffmpeg_error is not None:
            raise SystemExit(ffmpeg_error)
        return
    disc_dir = optional_discs._christie_disc_dir(root)
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        _save_doa4_disc(root, disc_path, replace=True)
        if ffmpeg_error is not None:
            raise SystemExit(ffmpeg_error)
        print(f"DOA4 soundtrack imported; build the game to finish importing {label}.", flush=True)
        return
    failed = False  # a refusal because the game runs is none: the next start imports from this disc
    running_costumes = False
    running_slopes = False
    any_imported = False
    suffix = "" if ffmpeg_error is not None else "; soundtrack was still imported"

    def run_slopes():
        nonlocal failed, running_slopes, any_imported
        print("Importing Christie DOA4 slope throws...", flush=True)
        had_slopes = optional_discs._has_christie_slope_throws(root)
        try:
            before = optional_discs._christie_identity(root)
            if refresh and had_slopes and optional_discs._saved_christie_doa3(root) is None:
                print("Kept the existing Christie DOA4 slope throws "
                      "(refreshing them needs a DOA3 Japan 3.1 or Europe 3.2 disc).", flush=True)
                code = None
            else:
                code = (optional_discs._import_christie_slope_throws(root, disc_path, subprocess.call, force=True)
                        if refresh else optional_discs._import_christie_slope_throws(root, disc_path, subprocess.call))
        except OSError as error:
            failed = True
            print(f"Warning: DOA4 slope throws import failed ({error}){suffix}.", flush=True)
        else:
            if code is None:
                pass
            elif code == optional_discs.RUNNING_EXIT:
                running_slopes = True
            elif code != 0:
                failed = True
                print(f"Warning: DOA4 slope throws import exited with {code}{suffix}.", flush=True)
            elif optional_discs._has_christie_slope_throws(root):
                any_imported = True
                print("Christie DOA4 slope throws imported.", flush=True)
            elif optional_discs._christie_identity(root) == before:  # else a newer import won, as its line said
                print(f"Warning: DOA4 slope throws need a DOA3 Japan (3.1) or Europe (3.2) disc{suffix}.", flush=True)

    # An interrupted Christie install lacking cos00.cat must be repaired first so DOA4 costumes include her.
    christie_dir = root / "private" / "christie"
    repair_christie_first = (slopes_needed and (christie_dir / ".installing").exists()
                             and not (christie_dir / "cos00.cat").is_file())
    if repair_christie_first:
        run_slopes()
        costumes_needed = (optional_discs._doa4_costumes_available(root)
                           and (refresh or not optional_discs._has_doa4_costumes(root)))
    if costumes_needed:
        print("Importing DOA4 costumes...", flush=True)
        try:
            code = optional_discs._import_doa4_costumes(root, disc_path, subprocess.call)
        except OSError as error:
            failed = True
            print(f"Warning: DOA4 costumes import failed ({error}){suffix}.", flush=True)
        else:
            if code == 0:
                any_imported = True
                print("DOA4 costumes imported.", flush=True)
            elif code == optional_discs.RUNNING_EXIT:
                running_costumes = True
            else:
                failed = True
                print(f"Warning: DOA4 costumes import exited with {code}{suffix}.", flush=True)
    if slopes_needed and not repair_christie_first:
        run_slopes()
    running_refused = running_costumes or running_slopes
    if not failed:
        _save_doa4_disc(root, disc_path, replace=True)
    if running_refused:
        running_label = _doa4_mods_label(running_costumes, running_slopes)
        queued_ok = False
        if refresh:
            try:
                optional_discs.queue_extras(root, disc_path)
                queued_ok = True
            except (OSError, ValueError):
                queued_ok = False
        can_restart = (queued_ok if refresh
                       else optional_discs.remembered_discs(root, needed=("doa4",)).get("doa4") == disc_path)
        if can_restart:
            if ffmpeg_error is None:
                print(f"DOA4 soundtrack imported; restart the game to load {running_label}.", flush=True)
            else:
                print(f"Restart the game to load {running_label}.", flush=True)
        else:
            print(f"Warning: {running_label} cannot use the saved disc on restart. "
                  "Import the disc again with the game closed.", flush=True)
    elif not failed and queued_before is not None:
        optional_discs._unqueue(root, "doa4", queued_before)
    if ffmpeg_error is not None and not any_imported:
        raise SystemExit(ffmpeg_error)


_NO_SNAPSHOT = object()
_UNREADABLE = object()


def _read_doaxbv_path_state(root):
    """Raw contents of private/doaxbv-path.txt, None if missing, or _UNREADABLE on error."""
    path_file = Path(root) / "private" / "doaxbv-path.txt"
    try:
        return path_file.read_bytes()
    except FileNotFoundError:
        return None
    except OSError:
        return _UNREADABLE


def _valid_afs_archive(source, name):
    """Match suit_recipe.c:read_archive_table without loading archive payloads."""
    found = source.find(name)
    if found is None or found[1] < 8:
        return False
    if hasattr(source, "read_at"):
        head = source.read_at(name, 0, 8)
    else:
        data = source.read(name)
        head = data[:8] if data is not None else None
    if not head or len(head) != 8 or head[:3] != b"AFS":
        return False
    count, = struct.unpack_from("<I", head, 4)
    if count > (1 << 20):
        return False
    table_size = count * 8
    if found[1] < 8 + table_size:
        return False
    if table_size == 0:
        return True
    if hasattr(source, "read_at"):
        table = source.read_at(name, 8, table_size)
    else:
        data = source.read(name)
        table = data[8:8 + table_size] if data is not None else None
    return table is not None and len(table) == table_size


def _has_doaxbv_suit_archives(source):
    """Whether source holds both readable DOAXBV swimsuit archives (and is not DOA2U)."""
    try:
        if source.find("datahdd2.afs") is not None:
            return False
        return _valid_afs_archive(source, "datahdd.afs") and _valid_afs_archive(source, "datadvd.afs")
    except (OSError, ValueError, struct.error):
        return False


def _sync_doaxbv(source_path, *, before_path_state=_NO_SNAPSHOT, swimsuit_disc_ok=None):
    """Remember a DOAXBV disc added via Jukebox and point the swimsuit switch at it."""
    root = Path(ROOT)
    disc_path = Path(source_path).resolve()
    disc = _doaxbv_disc_path(disc_path)
    music_only = disc is None or swimsuit_disc_ok is False
    if music_only:
        print("DOAXBV soundtrack imported (music only); disc is missing readable swimsuit archives.",
              flush=True)
    # launcher.json and doaxbv-path.txt must name one disc, so a choice to keep stops both writes.
    kept = None
    if before_path_state is _UNREADABLE:
        kept = "existing"
    elif before_path_state is not _NO_SNAPSHOT and _read_doaxbv_path_state(root) != before_path_state:
        kept = "newer"
    if kept:
        if not music_only:
            print(f"DOAXBV soundtrack imported; kept the {kept} DOAXBV disc choice.", flush=True)
        return
    if not music_only:
        path_file = root / "private" / "doaxbv-path.txt"
        path_file.parent.mkdir(parents=True, exist_ok=True)
        atomic_text(str(path_file), str(disc))
        print("DOAXBV soundtrack imported; swimsuits will use this disc.", flush=True)
    optional_discs.remember_discs(root, {"doaxbv": disc_path})


def _doaxbv_swimsuit_folder(path):
    """Return the extracted DOAXBV folder for a swimsuit-only folder or its datahdd/datadvd archive."""
    candidate = Path(path)
    if candidate.is_file() and candidate.name.lower() in ("datahdd.afs", "datadvd.afs"):
        candidate = candidate.parent
    if optional_discs._is_doaxbv_folder(candidate):
        return candidate
    return None


def _sync_doaxbv_swimsuits_only(folder, *, swimsuit_disc_ok=None):
    """Save a swimsuit-only DOAXBV folder to private/doaxbv-path.txt when it has readable archives."""
    root = Path(ROOT)
    disc = Path(folder).resolve()
    if swimsuit_disc_ok is False:
        raise SystemExit(f"{disc.name} is missing readable datahdd.afs or datadvd.afs.")
    path_file = root / "private" / "doaxbv-path.txt"
    path_file.parent.mkdir(parents=True, exist_ok=True)
    atomic_text(str(path_file), str(disc) + "\n")
    print(f"DOAXBV swimsuits disc set to {disc.name}.", flush=True)


def _doa3_mods_label(costumes, christie):
    if costumes and christie:
        return "DOA3 costumes and Christie"
    return "DOA3 costumes" if costumes else "DOA3 Christie"


_DOA3_CHRISTIE_REGION_NOTE = "Note: playable Christie requires a DOA3 Japan (3.1) or Europe (3.2) disc."


def _sync_doa3(source_path, *, refresh=False):
    """Remember a DOA3 disc added via the launcher or Jukebox and import its costumes and Christie when safe."""
    root = Path(ROOT)
    disc_path = Path(source_path).resolve()
    queued_before = optional_discs._queued_extras(root).get("doa3")
    optional_discs.remember_discs(root, {"doa3": disc_path})
    optional_discs.retry_doa3_costumes(root)
    optional_discs.retry_doa4_imports(root, ("christie-slopes",))  # they are converted from both discs
    costumes_needed = (optional_discs._doa3_costumes_available(root)
                       and (refresh or not optional_discs._has_doa3_costumes(root)))
    christie_available = optional_discs._christie_available(root)
    christie_missing = christie_available and not optional_discs._has_christie(root)
    christie_supported = optional_discs._doa3_supports_christie(disc_path) if christie_available else False
    christie_needed = christie_available and christie_supported and (refresh or christie_missing)
    region_note = christie_missing and not christie_supported
    # A US DOA3 refresh must not downgrade a remembered JP/EU disc's 31 costumes back to 29.
    costumes_disc = disc_path
    if refresh and costumes_needed and not christie_supported:
        saved_jp = optional_discs._saved_christie_doa3(root)
        if saved_jp is not None:
            costumes_disc = saved_jp
    if not costumes_needed and not christie_needed:
        if region_note:
            print(_DOA3_CHRISTIE_REGION_NOTE, flush=True)
        return
    label = _doa3_mods_label(costumes_needed, christie_needed)
    try:
        import game_process
    except ImportError as error:
        if region_note:
            print(_DOA3_CHRISTIE_REGION_NOTE, flush=True)
        print(f"Warning: {label} could not check if the game is running ({error}); "
              "soundtrack was still imported.", flush=True)
        return
    if game_process.game_running(root):
        need_queue = christie_needed or refresh
        queued_ok = False
        if need_queue:
            try:
                optional_discs.queue_extras(root, costumes_disc if not christie_needed else disc_path)
                queued_ok = True
            except (OSError, ValueError):
                queued_ok = False
        saved_ok = optional_discs.remembered_discs(root, needed=("doa3",)).get("doa3") == disc_path
        if region_note:
            print(_DOA3_CHRISTIE_REGION_NOTE, flush=True)
        if (not need_queue and saved_ok) or (need_queue and queued_ok):
            print(f"DOA3 soundtrack imported; restart the game to load {label}.", flush=True)
        else:
            print(f"Warning: {label} cannot use the saved disc on restart. "
                  "Import the disc again with the game closed.", flush=True)
        return
    disc_dir = optional_discs._christie_disc_dir(root)
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        if region_note:
            print(_DOA3_CHRISTIE_REGION_NOTE, flush=True)
        print(f"DOA3 soundtrack imported; build the game to finish importing {label}.", flush=True)
        return
    christie_ok = False
    costumes_ok = False
    running_christie = False
    running_costumes = False
    if region_note:
        print(_DOA3_CHRISTIE_REGION_NOTE, flush=True)
    if christie_needed:
        print("Importing playable Christie...", flush=True)
        try:
            code = optional_discs._import_christie(root, disc_path, subprocess.call)
        except OSError as error:
            print(f"Warning: DOA3 Christie import failed ({error}); soundtrack was still imported.", flush=True)
        else:
            if code == 0:
                christie_ok = True
                print("Playable Christie imported.", flush=True)
            elif code == optional_discs.RUNNING_EXIT:
                running_christie = True
            else:
                print(f"Warning: DOA3 Christie import exited with {code}; soundtrack was still imported.", flush=True)
    if costumes_needed:
        print("Importing DOA3 costumes...", flush=True)
        try:
            code = optional_discs._import_doa3_costumes(root, costumes_disc, subprocess.call, disc_dir=disc_dir)
        except OSError as error:
            print(f"Warning: DOA3 costumes import failed ({error}); soundtrack was still imported.", flush=True)
        else:
            if code == 0:
                costumes_ok = True
                if not christie_needed:
                    print("DOA3 soundtrack and costumes imported.", flush=True)
                else:
                    print("DOA3 costumes imported.", flush=True)
            elif code == optional_discs.RUNNING_EXIT:
                running_costumes = True
            else:
                print(f"Warning: DOA3 costumes import exited with {code}; soundtrack was still imported.", flush=True)
    running_refused = running_christie or running_costumes
    if running_refused:
        running_label = _doa3_mods_label(running_costumes, running_christie)
        need_queue = running_christie or refresh
        queued_ok = False
        if need_queue:
            try:
                optional_discs.queue_extras(root, disc_path if running_christie else costumes_disc)
                queued_ok = True
            except (OSError, ValueError):
                queued_ok = False
        saved_ok = optional_discs.remembered_discs(root, needed=("doa3",)).get("doa3") in (disc_path, costumes_disc)
        if (not need_queue and saved_ok) or (need_queue and queued_ok):
            print(f"DOA3 soundtrack imported; restart the game to load {running_label}.", flush=True)
        else:
            print(f"Warning: {running_label} cannot use the saved disc on restart. "
                  "Import the disc again with the game closed.", flush=True)
    if (not running_refused and not region_note and queued_before is not None
            and (not christie_needed or christie_ok) and (not costumes_needed or costumes_ok)):
        optional_discs._unqueue(root, "doa3", queued_before)
    if christie_ok and costumes_ok:
        print("DOA3 soundtrack, costumes, and playable Christie imported.", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", nargs="?", help="the disc image, its extracted folder, or bgm.afs / snd.afs")
    parser.add_argument("--out", default=DEFAULT_OUT, help="the Jukebox's albums (default jukebox)")
    parser.add_argument("--ffmpeg", help="ffmpeg with the xma1 decoder (default: the build's tools/ffmpeg, else PATH)")
    parser.add_argument("--adx-encoder", help="recomp_adx_encode (default: the one the game's build made)")
    parser.add_argument("--detect", action="store_true", help="print doa2u, doa3, doa4, doaxbv, doad or playstation and stop")
    parser.add_argument("--level", action="store_true",
                        help="level the loudness of every album already imported (no disc needed)")
    parser.add_argument("--refresh", action="store_true",
                        help="re-import costumes, Christie, and hit voices even when already installed")
    parser.add_argument("--soundtrack-only", action="store_true", help=argparse.SUPPRESS)
    args = parser.parse_args()
    if args.level:
        encoder = find_encoder(args.adx_encoder)
        try:
            for name in sorted(os.listdir(args.out)) if os.path.isdir(args.out) else []:
                level_album(os.path.join(args.out, name), encoder)
        except FileNotFoundError as error:
            raise SystemExit(missing_message(error, None))
        return 0
    if not args.source:
        parser.error("give a disc, or --level")
    if not args.soundtrack_only and optional_discs.playstation_costumes(Path(args.source)):
        if args.detect:
            print("playstation")
            return 0
        if _is_install_jukebox_out(args.out):  # these discs give costumes only
            return optional_discs.import_costumes(ROOT, args.source)
    source_arg = args.source
    doaxbv_folder = _doaxbv_swimsuit_folder(source_arg)
    if doaxbv_folder is not None:
        source_arg = str(doaxbv_folder)
    try:
        source = open_source(source_arg)
    except (OSError, ValueError) as error:
        if args.detect:
            print("unknown")
            return 0
        raise SystemExit(str(error))
    ffmpeg = None
    doa4_ffmpeg_error = None
    sync_doa3 = False
    sync_doa4 = False
    sync_doaxbv = False
    sync_doaxbv_suits_only = False
    sync_doad = False
    settings_before = None
    before_doaxbv_path = _NO_SNAPSHOT
    doaxbv_suits_ok = None
    try:
        game = detect(source)
        if game is None and doaxbv_folder is not None:
            if args.detect:
                print("doaxbv")
                return 0
            if not args.soundtrack_only and _is_install_jukebox_out(args.out):
                doaxbv_suits_ok = _has_doaxbv_suit_archives(source)
                sync_doaxbv_suits_only = True
            else:
                raise SystemExit("Not a Dead or Alive 3, Dead or Alive 4, Dead or Alive Xtreme "
                                 "Beach Volleyball or Dead or Alive Dimensions disc.")
        elif args.detect:
            print(game or "unknown")
            return 0
        elif game == "doa3":
            import_doa3(source, args.out, find_encoder(args.adx_encoder))
            sync_doa3 = (not args.soundtrack_only
                         and _is_disc_or_folder_source(source_arg)
                         and source.find("loadfile.afs") is not None
                         and _is_install_jukebox_out(args.out))
        elif game == "doaxbv":
            before_doaxbv_path = _read_doaxbv_path_state(ROOT)
            import_doax(source, args.out, find_encoder(args.adx_encoder))
            sync_doaxbv = (not args.soundtrack_only and _is_install_jukebox_out(args.out)
                           and _is_disc_or_folder_source(source_arg))
            if sync_doaxbv:
                doaxbv_suits_ok = _has_doaxbv_suit_archives(source)
        elif game == "doa4":
            sync_doa4 = (not args.soundtrack_only and _is_install_jukebox_out(args.out)
                         and _is_disc_or_folder_source(source_arg))
            try:
                ffmpeg = resolve_ffmpeg(args.ffmpeg)
            except FileNotFoundError as error:
                if not sync_doa4:
                    raise
                doa4_ffmpeg_error = missing_message(error, error.filename)
            except ValueError as error:
                if not sync_doa4:
                    raise
                doa4_ffmpeg_error = str(error)
            if sync_doa4:
                # Without a saved DOA4 disc, record this one before publishing tracks.txt so closing
                # or soft-resetting right after album publish still lets Play resume extras.
                if doa4_ffmpeg_error is None:
                    try:
                        _save_doa4_disc(Path(ROOT), Path(source_arg).resolve(), replace=False)
                    except OSError:
                        pass
                # Another disc's failure stays recorded: Play still finishes its extras from the saved one.
                optional_discs.retry_doa4_imports(ROOT, [
                    key for key in optional_discs.FAILED_DOA4
                    if optional_discs.doa4_import_failed(ROOT, key, source_arg)])
                settings_before = _settings_stamp(ROOT)
            if doa4_ffmpeg_error is None:
                import_doa4(source, args.out, ffmpeg, find_encoder(args.adx_encoder))
        elif game == "doa2u":
            import_doa2u(source, args.out, find_encoder(args.adx_encoder))
        elif game == "doad":
            import_doad(source, args.out, find_encoder(args.adx_encoder))
            sync_doad = (not args.soundtrack_only and _is_install_jukebox_out(args.out)
                         and _is_disc_or_folder_source(source_arg))
        else:
            raise SystemExit("Not a Dead or Alive 3, Dead or Alive 4, Dead or Alive Xtreme "
                             "Beach Volleyball or Dead or Alive Dimensions disc.")
    except FileNotFoundError as error:
        raise SystemExit(missing_message(error, ffmpeg))
    except ValueError as error:  # a corrupt archive or bank is the disc's problem, not a crash
        raise SystemExit(str(error))
    finally:
        source.close()
    if sync_doa3:
        try:
            _sync_doa3(source_arg, refresh=args.refresh)
        except OSError as error:
            print(f"Warning: DOA3 extras import failed ({error}); soundtrack was still imported.", flush=True)
    if sync_doa4:
        try:
            _sync_doa4_stages(source_arg, refresh=args.refresh)
            _sync_doa4(source_arg, settings_before, refresh=args.refresh, ffmpeg_error=doa4_ffmpeg_error)
        except OSError as error:
            if doa4_ffmpeg_error is not None:
                raise SystemExit(doa4_ffmpeg_error)
            print(f"Warning: DOA4 extras import failed ({error}); soundtrack was still imported.", flush=True)
    if sync_doaxbv:
        try:
            _sync_doaxbv(source_arg, before_path_state=before_doaxbv_path,
                         swimsuit_disc_ok=doaxbv_suits_ok)
        except OSError as error:
            print(f"Warning: DOAXBV disc path could not be saved ({error}); soundtrack was still imported.",
                  flush=True)
    if sync_doaxbv_suits_only:
        try:
            _sync_doaxbv_swimsuits_only(source_arg, swimsuit_disc_ok=doaxbv_suits_ok)
        except OSError as error:
            raise SystemExit(f"DOAXBV disc path could not be saved ({error}).")
    if sync_doad:
        try:
            optional_discs.remember_discs(Path(ROOT), {"doad": Path(source_arg).resolve()})
        except OSError:
            pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
