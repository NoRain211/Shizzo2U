#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive Xtreme 2 (Xbox 360) swimsuits from your own disc for DOA2U's swimsuit switch.

Writes private/doax2-suits.pack, which the game reads beside the DOAXBV recipes
(docs/doaxbv-swimsuits.md). It holds converted game data: never commit or share it.
Requires numpy (`pip install numpy`).

    python tools/import_doax2_swimsuits.py path/to/doax2.iso
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
import hashlib
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile

import costume_doax2 as doax2
from costume_format import AfsReader, require_numpy
from disc_source import detect, open_source
from game_process import PACKAGES_EXIT, RUNNING_EXIT, refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
PACK_NAME = "doax2-suits.pack"
# suit_recipe.c's pack of finished DXC1 images.
PACK_HEAD = struct.pack("<4sI", b"DXP1", 2)
SUIT_ARCHIVES = ("werone.afs", "wertwo.afs")
# A suit's number names it to other players online, so it comes from its place on the disc.
FIRST_ID, ARCHIVE_IDS = 1000, 500
SHEER = ("vcr_cm_c_m",)  # see-through over the chest, so left out: no fighter is drawn bare

_worker = {}


def list_suits(source):
    """[(number, archive, XPR2 entry, name)] of the suits to import, in disc order."""
    suits, colors = [], {}
    for a, archive in enumerate(SUIT_ARCHIVES):
        with AfsReader.open_disc(source, archive) as afs:
            for entry in range(0, len(afs.names) - 1, 2):
                stem = afs.names[entry] or ""
                owner, _, style = stem.partition("_")
                if owner not in doax2.OWNERS or stem in SHEER or afs.names[entry + 1] != stem:
                    continue
                colors[stem] = colors.get(stem, 0) + 1
                label = style.removesuffix("_m").replace("_", "-").upper()
                suits.append((FIRST_ID + a * ARCHIVE_IDS + entry // 2, archive, entry,
                              # The browser's small captions show only the start.
                              f"{label} {colors[stem]} {doax2.OWNERS[owner]} (DOAX2)"))
    return suits


def _start_worker(path):
    """Each worker reads the disc itself and keeps the bodies it dresses."""
    source = open_source(path)
    with AfsReader.open_disc(source, "chr.afs") as afs:
        morphs = afs.read_named("hand_vacance.bin")
        bodies = {code: doax2.body(code, afs.read_named(f"{code}1.tpr"), afs.read_named(f"{code}1.cat"), morphs)
                  for code in doax2.GIRLS}
    _worker.update(source=source, bodies=bodies)


def _convert(suit):
    """(suit, {girl: chunks}, errors)."""
    _number, archive, entry, name = suit
    dressed, errors, fitted = {}, [], {}
    with AfsReader.open_disc(_worker["source"], archive) as afs:
        model, cat = afs.read(entry), afs.read(entry + 1)
    for code, (body, skeleton) in _worker["bodies"].items():
        shape = doax2.GIRLS[code][1]
        try:
            if shape not in fitted:  # Lei Fang and Hitomi share one
                fitted[shape] = doax2.suit(model, cat, shape, skeleton, len(body.textures))
            if fitted[shape] is not None:
                dressed[code] = doax2.image_chunks(body, fitted[shape], skeleton)
        except (ValueError, IndexError, KeyError, struct.error) as error:
            errors.append(f"{doax2.OWNERS[code]}: {error}")
    return suit, dressed, errors


def write_pack(path, converted):
    """Write (suit, {girl: chunks}, errors) results as a pack, storing equal chunks once. Returns its suit count."""
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    codes = list(doax2.GIRLS)
    chunks, places, suits, at = {}, [], [], 0
    with tempfile.TemporaryFile(dir=path.parent) as data:
        for (number, _archive, _entry, name), dressed, errors in converted:
            if errors:
                print(f"Skipped {name}: {'; '.join(errors)}", flush=True)
            for code, image in dressed.items():
                refs = []
                for chunk in image:
                    key = hashlib.sha256(chunk).digest()
                    if key not in chunks:
                        chunks[key] = len(places)
                        places.append((at, len(chunk)))
                        data.write(chunk)
                        at += len(chunk)
                    refs.append(chunks[key])
                suits.append((codes.index(code), number, name, refs))
        if not suits:
            raise ValueError("no swimsuit on this disc could be converted")
        if at > 0xFFFFFFFF:
            raise ValueError("the converted swimsuits do not fit a pack")
        suits.sort(key=lambda suit: suit[:2])
        head = [PACK_HEAD, struct.pack("<4I", len(codes), len(suits), len(places), sum(len(s[3]) for s in suits))]
        for code in codes:
            name, _shape, up, forward = doax2.GIRLS[code]
            head.append(struct.pack("<16s2f", name.encode(), up, forward))
        first = 0
        for girl, number, name, refs in suits:
            head.append(struct.pack("<2I48s2I", girl, number, name.encode("latin1")[:47], first, len(refs)))
            first += len(refs)
        head += [struct.pack(f"<{len(suit[3])}I", *suit[3]) for suit in suits]
        head += [struct.pack("<2I", *place) for place in places]
        data.seek(0)
        with tempfile.NamedTemporaryFile(dir=path.parent, prefix=path.name + ".", suffix=".tmp", delete=False) as out:
            staging = Path(out.name)
            try:
                out.write(b"".join(head))
                shutil.copyfileobj(data, out, 1 << 20)
            except BaseException:
                out.close()
                staging.unlink(missing_ok=True)
                raise
    try:
        staging.replace(path)
    except BaseException:
        staging.unlink(missing_ok=True)
        raise
    return len(suits)


def import_doax2(path, out, jobs=4):
    require_numpy()
    source = open_source(path)
    try:
        if detect(source) != "doax2":
            raise ValueError(f"{Path(path).name} is not a Dead or Alive Xtreme 2 disc")
        suits = list_suits(source)
    finally:
        source.close()
    print(f"Converting {len(suits)} DOAX2 swimsuits...", flush=True)
    with ProcessPoolExecutor(max_workers=max(1, jobs), initializer=_start_worker, initargs=(str(path),)) as pool:
        count = write_pack(out, pool.map(_convert, suits))
    print(f"{count} fitted DOAX2 swimsuits written to {Path(out).name}.", flush=True)
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="DOAX2 ISO or extracted disc folder")
    parser.add_argument("--out", default=str(ROOT / "private" / PACK_NAME), help=f"default: private/{PACK_NAME}")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    args = parser.parse_args(argv)
    if refuse_if_running(ROOT):  # the game keeps the pack open
        return RUNNING_EXIT
    try:
        return import_doax2(args.source, args.out, args.jobs)
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOAX2 swimsuit import failed: {error}", file=sys.stderr)
        return PACKAGES_EXIT if isinstance(error, ImportError) else 1


if __name__ == "__main__":
    sys.exit(main())
