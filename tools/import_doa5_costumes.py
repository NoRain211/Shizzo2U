#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 5 Last Round costumes from your own PC copy into DOA2U's mods/ folder.

Reads the installed game (game.exe and its .lnk/.bin archives, DLC included),
keeps DOA2U's own head and hair on every costume of the fighters DOA2U has (or
with --doa5-heads its default DOA5 ones), moves it onto the fighter's stock
DOA2U skeleton, and writes
mods/doa5-<fighter>/costumes/<number>/<slot>.{xpr,cat,mcl}, with its normal and
specular maps in mods/doa5-<fighter>/materials/<costume>/. Hayate's costumes go
on Ein, and Christie's need an imported Christie (private/christie).

Requires a built DOA2U disc in --disc (private/play-disc), numpy and
Pillow>=11.2.1. Nothing written into mods/ may be committed.

    python tools/import_doa5_costumes.py "C:/Games/Dead or Alive 5 Last Round"
    python tools/import_doa5_costumes.py "C:/Games/Dead or Alive 5 Last Round" --only kas00 aya03
    python tools/import_doa5_costumes.py "C:/Games/Dead or Alive 5 Last Round" --doa5-heads
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
from functools import lru_cache
import json
import os
from pathlib import Path
import struct
import sys
import traceback

# Before numpy loads: a pool of workers each running a thread per core crawls.
os.environ.setdefault("OPENBLAS_NUM_THREADS", "1")

from costume_doa2_head import SOURCE
from costume_doa4 import tag8_skeleton
from costume_doa4_rig import PARENT, load_stock_host_data
from costume_doa5 import convert_doa5_costume
from costume_doa5_data import CHARACTERS, Game
from costume_format import (
    ALL_FIGHTERS,
    MAX_EXTRA_SLOTS,
    AfsReader,
    allocate_primary_slot,
    decrypt_doa2u,
    extra_pair_counts_in,
    next_slots_in,
    occupied_slots_in,
    publish_mod_files,
    require_numpy,
    safe_mod_dir,
)
from game_process import refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
# Prefixed with "._" so mod_loader.c skips it (never hashed into online digests).
MANIFEST_REL = Path("costumes", "._doa5_manifest.json")
# An unused costume number still holds a body, of one polygon.
SMALLEST_BODY = 0x20000

_game = None


def host_of(fighter):
    return "ein" if fighter == "hyt" else fighter


def mod_name(fighter):
    return f"doa5-{fighter}"


def installed_stems(out_dir, fighter):
    """{costume name: relative stem} from an earlier import."""
    try:
        text = (safe_mod_dir(out_dir, mod_name(fighter)) / MANIFEST_REL).read_text(encoding="utf-8")
        return {k: v for k, v in json.loads(text)["stems"].items() if isinstance(v, str)}
    except (OSError, ValueError, KeyError, AttributeError):
        return {}


def material_paths(out_dir, name):
    """An installed costume's maps, relative to its mod."""
    mod = safe_mod_dir(out_dir, mod_name(name[:3]))
    return [p.relative_to(mod) for p in (mod / "materials" / name).glob("*.dds")]


def plan_slots(names, out_dir):
    """{name: (fighter number, slot)}: an earlier import's slots stay, so saved picks still fit."""
    fighters = {name[:3] for name in names}
    # Costumes of ours that this run leaves alone keep their slots too.
    kept = {name: stem for f in CHARACTERS.values() for name, stem in installed_stems(out_dir, f).items()}
    ours = {mod_name(f) for f in CHARACTERS.values()}
    occupied = occupied_slots_in(out_dir, ignore_mods=ours)
    following = next_slots_in(out_dir, ignore_mods=ours)
    pairs = extra_pair_counts_in(out_dir, ignore_mods=ours)
    plan = {}
    for name, stem in sorted(kept.items()):
        number = ALL_FIGHTERS[host_of(name[:3])][0]
        folder, _, slot = stem.removeprefix("costumes/").partition("/")
        if folder == f"{number:02d}" and slot.isdigit() and int(slot) < MAX_EXTRA_SLOTS \
                and int(slot) not in occupied.setdefault(number, set()):
            occupied[number].add(int(slot))
            following[number] = max(following.get(number, 0), int(slot) + 1)
            pairs[number] = pairs.get(number, 0) + 1
            plan[name] = (number, int(slot))
    for name in sorted(names):
        if name in plan:
            continue
        number = ALL_FIGHTERS[host_of(name[:3])][0]
        slot = allocate_primary_slot(following, occupied, number)
        pairs[number] = pairs.get(number, 0) + 1
        if slot is None or pairs[number] > MAX_EXTRA_SLOTS:
            raise ValueError(f"fighter {host_of(name[:3])} has more than {MAX_EXTRA_SLOTS} add-on costumes:"
                             " disable some of its mods, or import fewer with --only")
        plan[name] = (number, slot)
    return {name: at for name, at in plan.items() if name in names or name[:3] in fighters}


def _start_worker(folder):
    global _game
    _game = Game(folder)


@lru_cache(maxsize=None)
def _fits_hat(hair):
    """True for hair shaped to go under a hat. Only costumes with a hat list one, not always first."""
    return any("hair_b" in p.object or "disp0" in p.object for p in _game.model(hair).parts)


def _convert(task):
    """Convert and install one costume; returns (name, line, error)."""
    name, costume, host, inputs, out_dir, stem = task
    try:
        models = [_game.body(costume)]
        if costume.hairs:
            look = next((h for h in costume.hairs if h.hair and _fits_hat(h.hair)), costume.hairs[0])
            models += [_game.model(resource) for resource in (look.face, look.hair) if resource]
        xpr, cat, mcl, notes, maps = convert_doa5_costume(name, models, host, **inputs)
        files = {stem.with_suffix(".xpr"): xpr, stem.with_suffix(".cat"): cat}
        if mcl:
            files[stem.with_suffix(".mcl")] = mcl
        files |= {Path("materials", name, file): data for file, data in maps.items()}
        old = {*material_paths(out_dir, name), stem.with_suffix(".mcl")} - files.keys()
        publish_mod_files(out_dir, mod_name(name[:3]), files, remove_paths=old)
        note = f" [{'; '.join(notes)}]" if notes else ""
        return name, f"{name}: {host} -> {stem.as_posix()} ({len(xpr)} xpr, {len(cat)} cat, {len(mcl)} mcl){note}", None
    except Exception:
        return name, None, traceback.format_exc()


def host_inputs(disc_dir, christie_dir, hosts, stock_heads=True):
    """{host: conversion arguments}. Christie has her own skeleton, and Hitomi's pose tables. With `stock_heads`
    the shapes and pose tables come from the stock costume that gives the head, for Christie her own."""
    stock = {("kor" if h == "cri" else h) for h in hosts}
    templates, offsets = load_stock_host_data(disc_dir, stock)
    with AfsReader.open_file(Path(disc_dir) / "DOA2" / "datahdd2.afs") as afs:
        shapes = {h: decrypt_doa2u(f"{h}00.xpr", afs.read_named(f"{h}00.xpr")) for h in stock}
        for h, number in SOURCE.items() if stock_heads else ():
            if h in stock:
                templates[h], shapes[h] = (decrypt_doa2u(name, afs.read_named(name))
                                           for name in (f"{h}{number:02d}.cat", f"{h}{number:02d}.xpr"))
    out = {h: dict(template=templates[h], offsets=offsets[h], stock_xpr=shapes[h]) for h in hosts if h != "cri"}
    if "cri" in hosts:
        cat = (christie_dir / "cos00.cat").read_bytes()
        skeleton = tag8_skeleton(cat)
        rows = [struct.unpack_from("<3f", skeleton, 16 * b) for b in range(15)]
        out["cri"] = dict(template=templates["kor"], offsets={b: rows[b] for b in PARENT}, stock_xpr=shapes["kor"],
                          skeleton=skeleton, joint_template=cat)
        if stock_heads:
            template, stock_xpr = ((christie_dir / f"cos{SOURCE['cri']:02d}.{kind}").read_bytes() for kind in ("cat", "xpr"))
            out["cri"].update(template=template, stock_xpr=stock_xpr)
    for arguments in out.values() if stock_heads else ():
        arguments["stock_head"] = True
    return out


def import_doa5(folder, disc_dir, out_dir, *, only=None, jobs=4, christie_dir=None, stock_heads=True):
    require_numpy()
    out_dir = Path(out_dir)
    game = Game(folder)
    christie_dir = Path(christie_dir) if christie_dir is not None else Path(disc_dir).parent / "christie"
    fighters = {n: f for n, f in CHARACTERS.items() if f != "cri" or (christie_dir / "cos00.cat").is_file()}
    costumes = {f"{fighter}{c.index:02d}": c for number, fighter in fighters.items()
                for c in game.costumes(number) if game.size(c.body) >= SMALLEST_BODY}
    if only:
        wanted = {n.lower() for n in only}
        if unknown := wanted - costumes.keys():
            raise ValueError(f"no such installed costume: {' '.join(sorted(unknown))}")
        costumes = {n: c for n, c in costumes.items() if n in wanted}
    if not costumes:
        print("No costumes of DOA2U's fighters found.")
        return 1

    plan = plan_slots(costumes.keys(), out_dir)
    stems = {name: Path("costumes", f"{number:02d}", f"{slot:02d}") for name, (number, slot) in plan.items()}
    inputs = host_inputs(disc_dir, christie_dir, {host_of(n[:3]) for n in costumes}, stock_heads)
    for fighter in sorted({n[:3] for n in costumes}):
        # First, so a stopped import finds its slots again, and no worker creates the folder.
        names = {n: s.as_posix() for n, s in sorted(stems.items()) if n[:3] == fighter}
        old = {} if only else installed_stems(out_dir, fighter)
        gone = [path for n, s in old.items() if n not in costumes
                for path in (*(Path(s).with_suffix(e) for e in (".xpr", ".cat", ".mcl")), *material_paths(out_dir, n))]
        if not only:
            names = {n: s for n, s in names.items() if n in costumes}
        manifest = json.dumps({"stems": names}, indent=2) + "\n"
        publish_mod_files(out_dir, mod_name(fighter), {MANIFEST_REL: manifest.encode()}, remove_paths=gone)

    tasks = [(name, c, host_of(name[:3]), inputs[host_of(name[:3])], out_dir, stems[name])
             for name, c in sorted(costumes.items())]
    failed = 0
    with ProcessPoolExecutor(max_workers=max(1, min(jobs, len(tasks))), initializer=_start_worker,
                             initargs=(folder,)) as pool:
        for done, (name, line, error) in enumerate(pool.map(_convert, tasks), 1):
            if error is None:
                print(f"[{done}/{len(tasks)}] {line}", flush=True)
            else:
                failed += 1
                print(f"[{done}/{len(tasks)}] {name}: ERROR\n{error}", file=sys.stderr, flush=True)
    print(f"Imported {len(tasks) - failed} DOA5 costume(s) into {out_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="Dead or Alive 5 Last Round folder (the one with game.exe)")
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--christie-dir", help="imported Christie folder (default: <disc>/../christie)")
    parser.add_argument("--only", nargs="+", help="convert only these costumes (e.g. kas00 aya03)")
    parser.add_argument("--doa5-heads", action="store_true",
                        help="use DOA5's heads and hair instead of DOA2U's own")
    parser.add_argument("--jobs", type=int, default=min(8, os.cpu_count() or 1), help="parallel worker count")
    args = parser.parse_args(argv)
    if Path(args.out).resolve() == (ROOT / "mods").resolve() and refuse_if_running(ROOT):
        return 1
    try:
        return import_doa5(args.source, args.disc, args.out, only=args.only, jobs=args.jobs,
                           christie_dir=args.christie_dir, stock_heads=not args.doa5_heads)
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA5 costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
