#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive Xtreme 2 (Xbox 360) swimsuits and accessories from your own disc for DOA2U's swimsuit switch.

Writes private/doax2-suits.pack and private/doax2-accessories.pack, which the game reads
beside the DOAXBV recipes (docs/doaxbv-swimsuits.md). They hold converted game data: never
commit or share them.
Requires numpy (`pip install numpy`).

    python tools/import_doax2_swimsuits.py path/to/doax2.iso
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
from concurrent.futures.process import BrokenProcessPool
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
from game_process import PACKAGES_EXIT, RUNNING_EXIT, RUNNING_MESSAGE, costume_publish_guard, refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
PACK_NAME = "doax2-suits.pack"
ACCESSORY_PACK_NAME = "doax2-accessories.pack"
# suit_recipe.c's pack of finished DXC1 images.
PACK_HEAD = struct.pack("<4sI", b"DXP1", 5)
SUIT_ARCHIVES = ("werone.afs", "wertwo.afs")
# A suit's number names it to other players online, so it comes from its place on the disc.
FIRST_ID, ARCHIVE_IDS = 1000, 500
# An accessory's is its kind's first, in costume_accessory.h's order, plus its place in the archive.
ACCESSORY_ARCHIVE = "itm.afs"
FIRST_ACCESSORY_ID, KIND_IDS = 2000, 500
KINDS = {"hea": "Headwear", "fac": "Glasses", "wri": "Wristwear", "ank": "Footwear"}

_worker = {}


def list_suits(source):
    """[(number, archive, XPR2 entry, name)] of the suits to import, in disc order."""
    suits, colors = [], {}
    for a, archive in enumerate(SUIT_ARCHIVES):
        with AfsReader.open_disc(source, archive) as afs:
            for entry in range(0, len(afs.names) - 1, 2):
                stem = afs.names[entry] or ""
                owner, _, style = stem.partition("_")
                if owner not in doax2.OWNERS or afs.names[entry + 1] != stem:
                    continue
                if entry // 2 >= ARCHIVE_IDS:
                    raise ValueError(f"{archive} has more than {ARCHIVE_IDS} swimsuit entries")
                colors[stem] = colors.get(stem, 0) + 1
                label = style.removesuffix("_m").replace("_", "-").upper()
                suits.append((FIRST_ID + a * ARCHIVE_IDS + entry // 2, archive, entry,
                              # The browser's small captions show only the start.
                              f"{label} {colors[stem]} {doax2.OWNERS[owner]} (DOAX2)"))
    return suits


def list_accessories(source):
    """[(number, archive, XPR2 entry, name)] of the accessories to import, in disc order."""
    items, counts = [], dict.fromkeys(KINDS, 0)
    try:
        afs = AfsReader.open_disc(source, ACCESSORY_ARCHIVE)
    except FileNotFoundError:
        raise ValueError(f"no {ACCESSORY_ARCHIVE} on the disc, so its accessories cannot be imported") from None
    with afs:
        for entry in range(0, len(afs.names) - 1, 2):
            stem = afs.names[entry] or ""
            kind = stem[4:7]
            if not stem.startswith("acc_") or kind not in KINDS or afs.names[entry + 1] != stem:
                continue
            if entry // 2 >= KIND_IDS:
                raise ValueError(f"{ACCESSORY_ARCHIVE} has more than {KIND_IDS} accessory entries")
            counts[kind] += 1
            number = FIRST_ACCESSORY_ID + list(KINDS).index(kind) * KIND_IDS + entry // 2
            items.append((number, ACCESSORY_ARCHIVE, entry, f"{KINDS[kind]} {counts[kind]}"))
    return items


class _GameRunningError(RuntimeError):
    """Raised if the game starts before a staged pack is published."""


def _start_worker(path):
    """Record the disc path so body loading happens inside _convert where errors propagate cleanly."""
    _worker.clear()
    _worker["path"] = path


def _ensure_worker():
    """Lazily open the disc and load all DOAX2 bodies for this worker."""
    if "bodies" in _worker:
        return
    source = open_source(_worker["path"])
    try:
        with AfsReader.open_disc(source, "chr.afs") as afs:
            morphs = afs.read_named("hand_vacance.bin")
            bodies = {code: doax2.body(code, afs.read_named(f"{code}1.tpr"), afs.read_named(f"{code}1.cat"), morphs)
                      for code in doax2.GIRLS}
    except BaseException:
        source.close()
        raise
    _worker.update(source=source, bodies=bodies)


def _convert(suit):
    """(suit, {girl: chunks}, errors)."""
    _ensure_worker()
    _number, archive, entry, name = suit
    dressed, errors, fitted = {}, [], {}
    with AfsReader.open_disc(_worker["source"], archive) as afs:
        model, cat = afs.read(entry), afs.read(entry + 1)
    for code, (body, skeleton) in _worker["bodies"].items():
        shape = doax2.GIRLS[code][1]
        key = (shape, len(body.textures), len(body.parts))
        try:
            if key not in fitted:  # Kasumi/Ayane and Lei Fang/Hitomi share body shapes
                fitted[key] = doax2.suit(model, cat, shape, skeleton, len(body.textures), len(body.parts))
            if fitted[key] is not None:
                dressed[code] = doax2.image_chunks(body, fitted[key], skeleton)
        except (ValueError, IndexError, KeyError, struct.error) as error:
            errors.append(f"{doax2.OWNERS[code]}: {error}")
    return suit, dressed, errors


def _convert_accessory(item):
    """(accessory, {girl: chunks}, errors)."""
    if "source" not in _worker:
        _worker["source"] = open_source(_worker["path"])
    _number, archive, entry, _name = item
    with AfsReader.open_disc(_worker["source"], archive) as afs:
        model, cat, kind = afs.read(entry), afs.read(entry + 1), afs.names[entry][4:7]

    def feet(code, first_texture):
        with AfsReader.open_disc(_worker["source"], "chr.afs") as bodies:
            return doax2.heel_feet(code, bodies.read_named(f"{code}1.tpr"), bodies.read_named(f"{code}1.cat"),
                                   first_texture)

    try:
        return item, doax2.accessory(model, cat, kind, feet), []
    except (ValueError, IndexError, KeyError, struct.error) as error:
        return item, {}, [str(error)]


def write_pack(path, converted, *, guard_root=None, what="swimsuit", pack_head=PACK_HEAD):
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
            raise ValueError(f"no {what} on this disc could be converted")
        present = {suit[0] for suit in suits}
        missing = [doax2.OWNERS[code] for i, code in enumerate(codes) if i not in present]
        if missing:
            print(f"Warning: no DOAX2 {what} converted for {', '.join(missing)}", file=sys.stderr, flush=True)
        if at > 0xFFFFFFFF:
            raise ValueError(f"the converted {what} data does not fit a pack")
        suits.sort(key=lambda suit: suit[:2])
        head = [pack_head, struct.pack("<4I", len(codes), len(suits), len(places), sum(len(s[3]) for s in suits))]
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
        fd, staging_name = tempfile.mkstemp(dir=path.parent, prefix=path.name + ".", suffix=".tmp")
        staging = Path(staging_name)
        try:
            with os.fdopen(fd, "wb") as out:
                out.write(b"".join(head))
                shutil.copyfileobj(data, out, 1 << 20)
            if guard_root is not None:
                with costume_publish_guard(guard_root) as game_closed:
                    if not game_closed:
                        print(RUNNING_MESSAGE, file=sys.stderr, flush=True)
                        raise _GameRunningError()
                    staging.replace(path)
            else:
                staging.replace(path)
        except BaseException:
            staging.unlink(missing_ok=True)
            raise
    return len(suits)


def import_doax2(path, out, jobs=4, *, accessories_out, guard_root=None):
    if Path(out).resolve() == Path(accessories_out).resolve():
        raise ValueError("the swimsuits and the accessories need different output files")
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
        count = write_pack(out, pool.map(_convert, suits), guard_root=guard_root)
    print(f"{count} fitted DOAX2 swimsuits written to {Path(out).name}.", flush=True)
    # Last, so a folder without the accessories' archive still brings its swimsuits.
    source = open_source(path)
    try:
        accessories = list_accessories(source)
    finally:
        source.close()
    print(f"Converting {len(accessories)} DOAX2 accessories...", flush=True)
    with ProcessPoolExecutor(max_workers=max(1, jobs), initializer=_start_worker, initargs=(str(path),)) as pool:
        count = write_pack(accessories_out, pool.map(_convert_accessory, accessories), guard_root=guard_root, what="accessory")
    print(f"{count} fitted DOAX2 accessories written to {Path(accessories_out).name}.", flush=True)
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="DOAX2 ISO or extracted disc folder")
    parser.add_argument("--out", default=str(ROOT / "private" / PACK_NAME), help=f"default: private/{PACK_NAME}")
    parser.add_argument("--accessories-out", help=f"default: {ACCESSORY_PACK_NAME} beside --out")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    args = parser.parse_args(argv)
    if refuse_if_running(ROOT):  # the game keeps the pack open
        return RUNNING_EXIT
    try:
        return import_doax2(args.source, args.out, args.jobs, guard_root=ROOT,
                            accessories_out=args.accessories_out or Path(args.out).with_name(ACCESSORY_PACK_NAME))
    except _GameRunningError:
        return RUNNING_EXIT
    except (OSError, ValueError, KeyError, ImportError, struct.error, BrokenProcessPool) as error:
        print(f"DOAX2 import failed: {error}", file=sys.stderr)
        return PACKAGES_EXIT if isinstance(error, ImportError) else 1


if __name__ == "__main__":
    sys.exit(main())
