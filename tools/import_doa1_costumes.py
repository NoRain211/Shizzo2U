#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 1 Ultimate costumes from your built DOA2U disc into DOA2U's mods/ folder.

DOA1U ships on DOA2U's own Disc 2, so this reads only --disc (private/play-disc)
and writes mods/doa1u-costumes/costumes/<fighter>/{slot[_C],sGG_C}.{xpr,cat}.
By default it skips the costumes DOA2U already has a newer version of. Raidou's
costumes go to Hayabusa and the test character's to Kasumi, as neither is in
DOA2U. Requires numpy (`pip install numpy`). Nothing written into mods/ may be
committed.

    python tools/import_doa1_costumes.py
    python tools/import_doa1_costumes.py --only kas06 rai00
"""
import argparse
from collections import Counter
import json
import os
from pathlib import Path
import re
import sys

from costume_doa1 import convert_doa1_costume
from costume_doa1_exe import read_costumes
from costume_doa4_rig import load_stock_host_data
from costume_format import (
    AfsReader,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    active_costume_keys_in,
    allocate_primary_slot,
    decrypt_doa2u,
    extra_pair_counts_in,
    next_slots_in,
    occupied_slots_in,
    publish_mod_files,
    require_numpy,
    run_parallel,
    safe_mod_dir,
)
from game_process import refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
MOD_NAME = "doa1u-costumes"
LAYOUT = 3  # raise when conversion changes, so that build_game.py converts installed costumes again
MANIFEST_REL = Path("costumes", "._doa1_manifest.json")
MAX_STOCK_EXTRAS = 8  # Matches extra_costumes.c's per-stock-group limit.

# DOA1U fighters that another DOA2U fighter wears: Bayman's old code, the test character, Raidou.
HOSTS = {"sam": "bay", "tra": "kas", "rai": "ryu"}

# Each row is a costume of its own followed by its Left/Right variants.
ROWS = (
    ("zac00", "zac01", "zac02"),  # crop top and leather trousers
    ("tin04", "tin03"),           # cowgirl
    ("jan00",),                   # red kung-fu suit
    ("jan02",),                   # long-sleeved tee and cargo trousers
    ("ryu00", "ryu01", "ryu02"),  # sleeveless ninja
    ("ryu03", "ryu04"),           # chest armour over a bodysuit
    ("kas00", "kas01"),           # kunoichi
    ("kas03", "kas04", "kas05"),  # sailor uniforms with plaid skirts
    ("kas06",),                   # bunny suit
    ("kas07", "kas08"),           # short dungarees
    ("gen00", "gen01", "gen02"),  # embroidered tunic
    ("gen03", "gen04"),           # Hawaiian shirt
    ("lei03", "lei04"),           # maid
    ("lei06",),                   # halter top and torn jeans
    ("lei07", "lei08"),           # bikini
    ("rai00", "rai01"),           # Raidou
    ("tra00",),                   # test character
)

# Colours DOA2U lacks of a costume it has -> that costume's stock group.
STOCK_VARIANTS = {
    "zac04": 2,  # gold alien suit
    "sam04": 5,  # yellow diver
}

# Older versions of costumes DOA2U already has (--include-duplicates or --only) -> stock group.
STOCK_DUPLICATES = {
    "zac03": 2,
    "tin00": 7, "tin01": 4, "tin02": 10, "tin05": 2, "tin06": 5,
    "jan01": 3, "jan03": 7, "jan04": 5,
    "kas02": 11,
    "sam00": 0, "sam01": 1, "sam02": 2, "sam03": 5,
    "lei00": 7, "lei01": 5, "lei02": 3, "lei05": 12,
}

COSTUMES = {*STOCK_VARIANTS, *STOCK_DUPLICATES, *(stem for row in ROWS for stem in row)}


def host_of(stem):
    return HOSTS.get(stem[:3], stem[:3])


def select(only=None, include_duplicates=False):
    """Return (rows, {stem: stock group}) to import. Naming one costume of a row selects the row."""
    stock = {**STOCK_VARIANTS, **STOCK_DUPLICATES}
    if not only:
        return ROWS, stock if include_duplicates else STOCK_VARIANTS
    wanted = {name.lower() for name in only}
    unknown = wanted.difference(stock, *ROWS)
    if unknown:
        raise ValueError(f"unknown DOA1U costume: {', '.join(sorted(unknown))}")
    return [row for row in ROWS if wanted & set(row)], {s: g for s, g in stock.items() if s in wanted}


def installed(mod_dir, manifest=MANIFEST_REL, known=COSTUMES):
    """Return {stem: "costumes/<fighter>/<name>"} of an earlier import."""
    try:
        stems = json.loads((Path(mod_dir) / manifest).read_text(encoding="utf-8"))["stems"]
        return {stem: rel for stem, rel in stems.items()
                if stem in known and re.fullmatch(r"costumes/\d\d/(\d{2,3}|s\d\d)(_\d)?", rel)}
    except (OSError, ValueError, KeyError, TypeError, AttributeError):
        return {}


def installed_layout(mod_dir):
    """The LAYOUT that converted every costume of an earlier import, or 0."""
    try:
        layout = json.loads((Path(mod_dir) / MANIFEST_REL).read_text(encoding="utf-8"))["layout"]
        return layout if isinstance(layout, int) else 0
    except (OSError, ValueError, KeyError, TypeError):
        return 0


def plan_layout(rows, stock, mods_dir, previous, mod_name=MOD_NAME):
    """Return {stem: "costumes/<fighter>/<name>"}, leaving out what a full fighter has no room for.

    `previous` lists the files this import replaces; costumes keep that position while it is free.
    """
    ours = {mod_name: list(previous.values())}
    occupied = occupied_slots_in(mods_dir, ignore_rel_by_mod=ours)
    next_slots = next_slots_in(mods_dir, ignore_rel_by_mod=ours)
    counts = extra_pair_counts_in(mods_dir, ignore_rel_by_mod=ours)
    taken = active_costume_keys_in(mods_dir, ignore_rel_by_mod=ours)
    # occupied_slots_in reads only XPRs, but publishing over a lone CAT would replace the player's file.
    for char_id, name in taken:
        if re.fullmatch(r"\d{2,3}(_\d)?", name):
            occupied.setdefault(char_id, set()).add(int(name.partition("_")[0]))
    plan = {}
    # A new costume never pushes out one that is already installed.
    held = Counter(FIGHTERS[host_of(stem)][0] for stem in previous.keys() & {*stock, *(s for row in rows for s in row)})

    def full(stem, char_id):
        return stem not in previous and counts.get(char_id, 0) + held[char_id] >= MAX_EXTRA_SLOTS

    def place(stem, char_id, name):
        held[char_id] -= stem in previous
        # An installed costume stays where it is when other mods took every place.
        rel = previous.get(stem) if name is None else f"costumes/{char_id:02d}/{name}"
        if rel is None or full(stem, char_id):
            print(f"{stem}: skipped, fighter {char_id:02d} has no room for another extra costume")
            return
        counts[char_id] = counts.get(char_id, 0) + 1
        taken.add((char_id, rel.rpartition("/")[2]))
        plan[stem] = rel

    def kept_name(stem, char_id, pattern):
        folder, _, name = previous.get(stem, "").rpartition("/")
        return name if folder == f"costumes/{char_id:02d}" and re.fullmatch(pattern, name) else None

    slots = {}
    for row in rows:
        char_id = FIGHTERS[host_of(row[0])][0]
        name = kept_name(row[0], char_id, r"\d{2,3}")
        used = occupied.setdefault(char_id, set())
        if name and int(name) < MAX_EXTRA_SLOTS and int(name) not in used:
            slots[row[0]] = int(name)
            used.add(int(name))
    for row in rows:
        char_id = FIGHTERS[host_of(row[0])][0]
        slot = slots.get(row[0])
        if slot is None and not full(row[0], char_id):
            slot = allocate_primary_slot(next_slots, occupied, char_id)
        for col, stem in enumerate(row):
            place(stem, char_id, None if slot is None else f"{slot:02d}_{col}" if col else f"{slot:02d}")

    # Costumes that keep their column go first, so a new one cannot take it.
    for stem in sorted(stock, key=lambda s: s not in previous):
        char_id = FIGHTERS[host_of(stem)][0]
        names = [f"s{stock[stem]:02d}_{col}" for col in range(MAX_STOCK_EXTRAS)]
        kept = kept_name(stem, char_id, f"s{stock[stem]:02d}_[0-7]")
        place(stem, char_id, next((n for n in (kept, *names) if n and (char_id, n) not in taken), None))
    return plan


def _convert_host(task):
    """Convert (disc folder, host fighter, costumes) to {stem: (xpr, cat)}."""
    disc, host, costumes = task
    _templates, offsets = load_stock_host_data(disc, [host])
    with AfsReader.open_file(disc / "DOA2" / "datahdd2.afs") as archive:
        model = f"{host}00.xpr"
        model = decrypt_doa2u(model, archive.read_named(model))
        cats = {name.lower(): decrypt_doa2u(name, archive.read_named(name)) for name in archive.names
                if name and name.lower().startswith(host) and name.lower().endswith(".cat")}
    out = {}
    for costume in costumes:
        source = (disc / "DOA1" / "data" / f"{costume.stem}.xpr").read_bytes()
        try:
            out[costume.stem] = convert_doa1_costume(
                costume, source, model, cats[f"{host}00.cat"], offsets[host], list(cats.values()))
        except ValueError as error:
            raise ValueError(f"{costume.stem}: {error}") from error
    return out


def import_costumes(disc_dir, out_dir, *, only=None, jobs=1, include_duplicates=False):
    """Convert DOA1U's costumes and publish them together as mods/doa1u-costumes."""
    require_numpy()
    disc, out_dir = Path(disc_dir), Path(out_dir)
    if not (disc / "Doa1.xbe").is_file():
        raise FileNotFoundError(f"{disc / 'Doa1.xbe'} not found; build the DOA2U game first")
    costumes = read_costumes((disc / "Doa1.xbe").read_bytes())
    rows, stock = select(only, include_duplicates)
    mod_dir = safe_mod_dir(out_dir, MOD_NAME)
    owned = installed(mod_dir)
    chosen = {*stock, *(stem for row in rows for stem in row)}
    replaced = {stem: rel for stem, rel in owned.items() if not only or stem in chosen}
    plan = plan_layout(rows, stock, out_dir, replaced)

    by_host = {}
    for stem in plan:
        by_host.setdefault(host_of(stem), []).append(costumes[stem])
    files = {}
    for host, pairs in zip(by_host, run_parallel(_convert_host, [(disc, *item) for item in by_host.items()], jobs)):
        for stem, (xpr, cat) in pairs.items():
            files[f"{plan[stem]}.xpr"], files[f"{plan[stem]}.cat"] = xpr, cat
            print(f"{stem}: {host} -> {MOD_NAME}/{plan[stem]} ({len(xpr)} xpr, {len(cat)} cat)")

    kept = {stem: rel for stem, rel in owned.items() if stem not in replaced}
    manifest = {"layout": installed_layout(mod_dir) if kept else LAYOUT, "stems": dict(sorted({**kept, **plan}.items()))}
    files[MANIFEST_REL.as_posix()] = (json.dumps(manifest, indent=2) + "\n").encode()
    gone = set(replaced.values()) - set(plan.values())
    publish_mod_files(out_dir, MOD_NAME, files, remove_paths=[rel + ext for rel in gone for ext in (".xpr", ".cat")])
    print(f"Imported {len(plan)} DOA1U costume(s) into {out_dir / MOD_NAME}")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--only", nargs="+", help="import only these costumes and their Left/Right variants")
    parser.add_argument("--jobs", type=int, default=min(12, os.cpu_count() or 1), help="parallel worker count")
    parser.add_argument("--include-duplicates", action="store_true",
                        help="also import the DOA1U versions of costumes DOA2U already has")
    args = parser.parse_args(argv)
    if Path(args.out).resolve() == (ROOT / "mods").resolve() and refuse_if_running(ROOT):
        return 1
    try:
        return import_costumes(args.disc, args.out, only=args.only, jobs=args.jobs,
                               include_duplicates=args.include_duplicates)
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA1U costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
