#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import the costumes only Dead or Alive 2: Hardcore (PS2) has into DOA2U's mods/ folder.

Reads your own US disc image (SLUS-20071), takes host data from your built DOA2U
disc (private/play-disc) and writes mods/doa2hc-costumes/costumes/<fighter>/
slot[_C].{xpr,cat}. Requires numpy (`pip install numpy`). Nothing written into
mods/ may be committed.

    python tools/import_doa2_costumes.py "Dead or Alive 2 Hardcore.iso"
    python tools/import_doa2_costumes.py "Dead or Alive 2 Hardcore.iso" --only kas06 lei05
"""
import argparse
import json
import os
from pathlib import Path
import struct
import sys

from costume_doa2ps2 import HardcoreDisc, convert_hardcore_costume
from costume_doa4_rig import load_stock_host_data
from costume_format import AfsReader, decrypt_doa2u, publish_mod_files, require_numpy, run_parallel, safe_mod_dir
from disc_source import resolve_disc_file
from game_process import refuse_if_running
from import_doa1_costumes import installed, plan_layout

ROOT = Path(__file__).resolve().parents[1]
MOD_NAME = "doa2hc-costumes"
MANIFEST_REL = Path("costumes", "._doa2hc_manifest.json")

# Each row is a costume of its own followed by its Left/Right variants.
ROWS = (
    ("kas06", "kas13"),  # winter coat and scarf: braid, then ponytail
    ("kas09",),          # white kunoichi with a sword
    ("kas10",),          # laced top and dark trousers
    ("aya06",),          # halter leotard with a sash
    ("aya07",),          # sleeveless top and white skirt
    ("tin03",),          # cat suit
    ("tin04",),          # torn denim
    ("lei05",),          # black evening dress
)


def select(only=None):
    """The rows to import. Naming one costume of a row selects the row."""
    if not only:
        return ROWS
    wanted = {name.lower() for name in only}
    unknown = wanted.difference(*ROWS)
    if unknown:
        raise ValueError(f"unknown Hardcore costume: {', '.join(sorted(unknown))}")
    return [row for row in ROWS if wanted & set(row)]


def _convert_host(task):
    """Convert (disc folder, Hardcore image, host fighter, stems) to {stem: (xpr, cat)}."""
    disc, source, host, stems = task
    templates, offsets = load_stock_host_data(disc, [host])
    with AfsReader.open_file(resolve_disc_file(disc, "DOA2/datahdd2.afs")) as archive:
        model = decrypt_doa2u(f"{host}00.xpr", archive.read_named(f"{host}00.xpr"))
    out = {}
    with HardcoreDisc(source) as hardcore:
        for stem in stems:
            try:
                out[stem] = convert_hardcore_costume(hardcore, stem, model, templates[host], offsets[host])
            except (ValueError, LookupError, OverflowError, struct.error) as error:
                # The disc check hashes only the executable, so a bad dump can get this far.
                raise ValueError(f"{stem}: {error}; {Path(source).name} may be damaged, so dump the disc again") from error
    return out


def import_costumes(source, disc_dir, out_dir, *, only=None, jobs=1):
    """Convert Hardcore's costumes and publish them together as mods/doa2hc-costumes."""
    disc, out_dir = Path(disc_dir), Path(out_dir)
    rows = select(only)
    with HardcoreDisc(source):  # refuse a wrong disc before reading anything else
        pass
    require_numpy()
    owned = installed(safe_mod_dir(out_dir, MOD_NAME), MANIFEST_REL, {stem for row in ROWS for stem in row})
    chosen = {stem for row in rows for stem in row}
    replaced = {stem: rel for stem, rel in owned.items() if not only or stem in chosen}
    plan = plan_layout(rows, {}, out_dir, replaced, MOD_NAME)

    by_host = {}
    for stem in plan:
        by_host.setdefault(stem[:3], []).append(stem)
    files = {}
    for host, pairs in zip(by_host, run_parallel(_convert_host, [(disc, source, *item) for item in by_host.items()], jobs)):
        for stem, (xpr, cat) in pairs.items():
            files[f"{plan[stem]}.xpr"], files[f"{plan[stem]}.cat"] = xpr, cat
            print(f"{stem}: {host} -> {MOD_NAME}/{plan[stem]} ({len(xpr)} xpr, {len(cat)} cat)")

    stems = {**{stem: rel for stem, rel in owned.items() if stem not in replaced}, **plan}
    files[MANIFEST_REL.as_posix()] = (json.dumps({"stems": dict(sorted(stems.items()))}, indent=2) + "\n").encode()
    gone = set(replaced.values()) - set(plan.values())
    publish_mod_files(out_dir, MOD_NAME, files, remove_paths=[rel + ext for rel in gone for ext in (".xpr", ".cat")])
    print(f"Imported {len(plan)} Hardcore costume(s) into {out_dir / MOD_NAME}")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="your Dead or Alive 2: Hardcore PlayStation 2 disc (US) as an .iso")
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
        print(f"Hardcore costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
