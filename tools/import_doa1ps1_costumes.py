#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import the costumes only the PlayStation Dead or Alive has into DOA2U's mods/ folder.

Reads your own US disc (SLUS-00606) as a .cue or its Track 01 .bin, takes host
data from your built DOA2U disc (private/play-disc) and writes
mods/doa1ps1-costumes/costumes/<fighter>/slot[_C].{xpr,cat}. Costumes that Dead or
Alive 1 Ultimate also has are left to import_doa1_costumes.py. Raidou's goes to
Hayabusa, as he is not in DOA2U. Requires numpy (`pip install numpy`). Nothing
written into mods/ may be committed.

    python tools/import_doa1ps1_costumes.py "Dead or Alive.cue"
    python tools/import_doa1ps1_costumes.py "Dead or Alive.cue" --only aya06 kas13
"""
import argparse
import json
import os
from pathlib import Path
import sys

from costume_doa1ps1 import convert_doa1ps1_costume, read_pack
from costume_doa4_rig import load_stock_host_data
from costume_format import AfsReader, decrypt_doa2u, publish_mod_files, require_numpy, run_parallel, safe_mod_dir
from disc_source import resolve_disc_file
from game_process import refuse_if_running
from import_doa1_costumes import host_of, installed, plan_layout

ROOT = Path(__file__).resolve().parents[1]
MOD_NAME = "doa1ps1-costumes"
MANIFEST_REL = Path("costumes", "._doa1ps1_manifest.json")

# Each row is a costume of its own followed by its Left/Right variants.
ROWS = (
    ("aya00", "aya01", "aya02"),  # short kimono with a large bow
    ("aya03", "aya04", "aya05"),  # red cardigan and trousers
    ("aya06", "aya07", "aya08"),  # halter top with a sheer skirt
    ("aya09", "aya10", "aya11"),  # bikini with a sheer bow
    ("aya12", "aya13"),           # bodysuit with a visor
    ("bas00", "bas01", "bas02", "bas03", "bas04"),  # wrestler with vest and bandana
    ("kas03",),                   # black trousers
    ("kas06",),                   # dark sailor uniform
    ("kas10", "kas11"),           # gym clothes
    ("kas12",),                   # school swimsuit
    ("kas13",),                   # angel
    ("lei03",),                   # red vest and shorts
    ("lei08",),                   # blue halter swimsuit
    ("lei09", "lei10"),           # long Chinese dress
    ("lei11", "lei12"),           # nurse
    ("lei13",),                   # purple leotard and stockings
    ("rai02",),                   # Raidou in dark clothes
    ("tin07", "tin08"),           # torn cloth and leopard skin
    ("tin09", "tin10"),           # police uniform
    ("tin11",),                   # stars and stripes swimsuit
    ("tin12", "tin13"),           # bunny suit
)


def select(only=None):
    """The rows to import. Naming one costume of a row selects the row."""
    if not only:
        return ROWS
    wanted = {name.lower() for name in only}
    unknown = wanted.difference(*ROWS)
    if unknown:
        raise ValueError(f"unknown PlayStation costume: {', '.join(sorted(unknown))}")
    return [row for row in ROWS if wanted & set(row)]


def _convert_host(task):
    """Convert (disc folder, PlayStation disc, host fighter, stems) to {stem: (xpr, cat)}."""
    disc, source, host, stems = task
    pack = read_pack(source)
    _templates, offsets = load_stock_host_data(disc, [host])
    with AfsReader.open_file(resolve_disc_file(disc, "DOA2/datahdd2.afs")) as archive:
        model = f"{host}00.xpr"
        model = decrypt_doa2u(model, archive.read_named(model))
        cats = {name.lower(): decrypt_doa2u(name, archive.read_named(name)) for name in archive.names
                if name and name.lower().startswith(host) and name.lower().endswith(".cat")}
    out = {}
    for stem in stems:
        try:
            out[stem] = convert_doa1ps1_costume(
                pack, stem, model, cats[f"{host}00.cat"], offsets[host], list(cats.values()))
        except ValueError as error:
            raise ValueError(f"{stem}: {error}") from error
    return out


def import_costumes(source, disc_dir, out_dir, *, only=None, jobs=1):
    """Convert the PlayStation costumes and publish them together as mods/doa1ps1-costumes."""
    disc, out_dir = Path(disc_dir), Path(out_dir)
    rows = select(only)
    read_pack(source)  # refuse a wrong disc before reading anything else
    require_numpy()
    owned = installed(safe_mod_dir(out_dir, MOD_NAME), MANIFEST_REL, {stem for row in ROWS for stem in row})
    chosen = {stem for row in rows for stem in row}
    replaced = {stem: rel for stem, rel in owned.items() if not only or stem in chosen}
    plan = plan_layout(rows, {}, out_dir, replaced, MOD_NAME)

    by_host = {}
    for stem in plan:
        by_host.setdefault(host_of(stem), []).append(stem)
    tasks = [(disc, source, host, stems) for host, stems in by_host.items()]
    files = {}
    for host, pairs in zip(by_host, run_parallel(_convert_host, tasks, jobs)):
        for stem, (xpr, cat) in pairs.items():
            files[f"{plan[stem]}.xpr"], files[f"{plan[stem]}.cat"] = xpr, cat
            print(f"{stem}: {host} -> {MOD_NAME}/{plan[stem]} ({len(xpr)} xpr, {len(cat)} cat)")

    stems = {**{stem: rel for stem, rel in owned.items() if stem not in replaced}, **plan}
    files[MANIFEST_REL.as_posix()] = (json.dumps({"stems": dict(sorted(stems.items()))}, indent=2) + "\n").encode()
    gone = set(replaced.values()) - set(plan.values())
    publish_mod_files(out_dir, MOD_NAME, files, remove_paths=[rel + ext for rel in gone for ext in (".xpr", ".cat")])
    print(f"Imported {len(plan)} PlayStation costume(s) into {out_dir / MOD_NAME}")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="your Dead or Alive PlayStation disc (US): the .cue or the Track 01 .bin")
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--only", nargs="+", help="import only these costumes and their Left/Right variants")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    args = parser.parse_args(argv)
    if Path(args.out).resolve() == (ROOT / "mods").resolve() and refuse_if_running(ROOT):
        return 1
    try:
        return import_costumes(args.source, args.disc, args.out, only=args.only, jobs=args.jobs)
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"PlayStation costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
