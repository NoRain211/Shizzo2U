#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 4 costumes from your own DOA4 disc into DOA2U's mods/ folder.

Reads XPR2 (.tpr) and CAT files straight from a Dead or Alive 4 Xbox 360 ISO,
extracted disc folder (chrone.afs, chrtwo.afs, chrthree.afs), or a local folder
of .tpr/.cat pairs, adapts each fighter's skeleton and eye-bone pivot to DOA2U's
stock templates in private/play-disc/DOA2/datahdd2.afs, and writes offline mod
additions into mods/<costume>/costumes/<fighter>/{slot,sGG_C,rNN}.{xpr,cat,mcl}.

Requires a built DOA2U disc in --disc (private/play-disc) and numpy
(`pip install numpy`). Nothing written into mods/ may be committed.

    python tools/import_doa4_costumes.py path/to/doa4.iso
    python tools/import_doa4_costumes.py path/to/doa4.iso --only kas06 kor01
    python tools/import_doa4_costumes.py path/to/doa4.iso --no-stock-replacements
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
import os
from pathlib import Path
import re
import shutil
import sys
import traceback

from costume_doa3 import require_numpy
from costume_doa4 import convert_doa4_costume, load_stock_host_data
import costume_doa4_x360 as x360
from costume_format import (
    AfsReader,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    write_if_changed,
)
from disc_source import detect, open_source

ROOT = Path(__file__).resolve().parents[1]
DOA4_ARCHIVES = ("chrone.afs", "chrtwo.afs", "chrthree.afs")
COSTUME_STEM = re.compile(r"^[a-z]{3}[0-9]{2}$")
HEAD_STEM = re.compile(r"^[a-z]{3}aa$")

# DOA4 remakes of outfits already present in stock DOA2U -> offline stock replacements
# (costumes/<cc>/r<raw_id>.{xpr,cat,mcl}); online play still uses stock DOA2U files.
STOCK_REPLACEMENT_OF = {
    "aya00": 2,   # purple ninja (stock aya02)
    "aya04": 3,   # blue vest + plaid skirt (stock aya03)
    "aya05": 18,  # black/cyan bodysuit (stock aya18)
    "bas02": 0,   # classic cowboy (stock bas00)
    "bay01": 0,   # orange flak vest + urban camo (stock bay00)
    "bay02": 5,   # dark grey scuba wetsuit (stock bay05)
    "ein00": 2,   # shirtless + red pants (stock ein02)
    "ein01": 3,   # white karate gi (stock ein03)
    "ein02": 4,   # white tank + cream pants (stock ein04)
    "gen00": 0,   # classic tiger-stripe robe (stock gen00)
    "gen01": 2,   # navy/red robe (stock gen02)
    "gen03": 5,   # white kung fu (stock gen05)
    "hel00": 5,   # black/white lace-up catsuit (stock hel05)
    "hel02": 2,   # navy ornate-scroll matador bodice (stock hel02)
    "kas00": 0,   # blue kunoichi (stock kas00)
    "kas01": 5,   # white sailor (stock kas05)
    "kas03": 4,   # navy sailor (stock kas04)
    "kas04": 16,  # crimson gold-chrysanthemum halter + pants (stock kas16)
    "kas05": 1,   # white/pink cherry-blossom kunoichi (stock kas01)
    "kor03": 0,   # denim jacket + yellow eagle tee + jeans (stock kor00)
    "lei06": 0,   # red classic phoenix qipao (stock lei00)
    "lei10": 17,  # blue classic phoenix qipao (stock lei17)
    "lei11": 1,   # white classic phoenix qipao (stock lei01)
    "lei12": 18,  # black classic phoenix qipao (stock lei18)
    "leo00": 5,   # dark tactical (stock leo05)
    "leo02": 0,   # desert camo shirt (stock leo00)
    "ryu00": 6,   # black leather falcon suit (stock ryu06)
    "ryu01": 0,   # unmasked classic black sleeveless ninja gi (stock ryu00)
    "ryu02": 8,   # red/black fiend (stock ryu08)
    "ryu03": 2,   # blue sleeveless (stock ryu02)
    "tin01": 2,   # black skull/filigree wrestling bikini (stock tin02)
    "tng00": 0,   # traditional Tengu (stock tng00)
    "zac02": 2,   # blue atom alien suit (stock zac02)
}

# DOA4 same-mesh recolors grouped onto one Cos. row (cycled via Left/Right).
VARIANT_OF = {
    "hyt03": ("hyt01", 1),  # navy/gold floral ceremonial ninja -> white/gold hyt01
    "kor05": ("kor02", 1),  # burgundy maid dress
    "kor06": ("kor02", 2),  # blue maid dress
    "kor07": ("kor02", 3),  # alt blue maid dress
    "kor09": ("kor00", 1),  # red/blue stripe top + light blue shorts
    "lei05": ("lei02", 1),  # green corset gown
}

# DOA4 recolors of stock DOA2U outfits attached to the stock row as s<stock_group>_<col>.
STOCK_VARIANT_OF = {
    "kas06": (0, 0),  # black/gold kunoichi -> Kasumi stock group 0 (Cos. 1)
    "tng02": (0, 0),  # grey-skin/grey-vest Tengu -> Tengu stock group 0 (Cos. 1)
}


def host_of_doa4(name):
    """Map a DOA4 costume stem (e.g. 'hyt01', 'kas06') to its DOA2U host, or None."""
    prefix = name[:3].lower()
    if prefix == "hyt":
        return "ein"
    return prefix if prefix in FIGHTERS else None


def plan_doa4_layout(names, *, stock_replacements=True):
    """Assign (name, host, relative_stem) for all playable DOA2U-fighter DOA4 costumes."""
    playable = []
    for raw in sorted(set(n.lower() for n in names)):
        host = host_of_doa4(raw)
        if host is None:
            continue
        if not stock_replacements and raw in STOCK_REPLACEMENT_OF:
            continue
        playable.append((raw, host))

    counts = {}
    base_slots = {}
    planned = []
    # Primary rows first so Left/Right variants can resolve their parent's slot.
    for name, host in playable:
        if name in VARIANT_OF or name in STOCK_VARIANT_OF or name in STOCK_REPLACEMENT_OF:
            continue
        char_id, _ = FIGHTERS[host]
        slot = counts.get(char_id, 0)
        if slot >= MAX_EXTRA_SLOTS:
            raise ValueError(f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra slots")
        counts[char_id] = slot + 1
        base_slots[name] = (char_id, slot)
        planned.append((name, host, Path("costumes", f"{char_id:02d}", f"{slot:02d}")))

    for name, host in playable:
        char_id, _ = FIGHTERS[host]
        if name in STOCK_REPLACEMENT_OF:
            raw_id = STOCK_REPLACEMENT_OF[name]
            planned.append((name, host, Path("costumes", f"{char_id:02d}", f"r{raw_id:02d}")))
        elif name in STOCK_VARIANT_OF:
            stock_group, col = STOCK_VARIANT_OF[name]
            planned.append((name, host, Path("costumes", f"{char_id:02d}", f"s{stock_group:02d}_{col}")))
        elif name in VARIANT_OF:
            parent, col = VARIANT_OF[name]
            if parent not in base_slots:
                raise ValueError(f"variant {name} references missing parent {parent}")
            parent_char, slot = base_slots[parent]
            planned.append((name, host, Path("costumes", f"{parent_char:02d}", f"{slot:02d}_{col}")))

    seen = set()
    for name, _host, rel_stem in planned:
        if rel_stem in seen:
            raise ValueError(f"duplicate target stem {rel_stem} for {name}")
        seen.add(rel_stem)
    return planned


def collect_doa4_sources(source_path):
    """Load playable DOA4 costume bodies and heads as {stem: (tpr_bytes, cat_bytes)}."""
    path = Path(source_path)
    # Plain folder of .tpr/.cat files (e.g. manually extracted costumes).
    if path.is_dir() and any(path.glob("*.tpr")) and not (path / "chrone.afs").is_file():
        bodies, heads = {}, {}
        for tpr in sorted(path.glob("*.tpr"), key=lambda p: p.stem.lower()):
            cat = tpr.with_suffix(".cat")
            if not cat.is_file():
                continue
            stem = tpr.stem.lower()
            if COSTUME_STEM.fullmatch(stem) and host_of_doa4(stem) is not None:
                bodies[stem] = (tpr.read_bytes(), cat.read_bytes())
            elif HEAD_STEM.fullmatch(stem) and host_of_doa4(stem) is not None:
                heads[stem] = (tpr.read_bytes(), cat.read_bytes())
        return bodies, heads

    source = open_source(str(source_path))
    try:
        if detect(source) != "doa4":
            raise ValueError("Choose a Dead or Alive 4 ISO, extracted disc folder, or .tpr/.cat folder")
        bodies, heads = {}, {}
        for arc in DOA4_ARCHIVES:
            with AfsReader.open_disc(source, arc) as afs:
                by_stem = {}
                for idx, name in enumerate(afs.names):
                    if not name:
                        continue
                    low = name.lower()
                    if low.endswith((".tpr", ".cat")):
                        by_stem.setdefault(low[:-4], {})[low[-3:]] = idx
                for stem, exts in sorted(by_stem.items()):
                    if "tpr" not in exts or "cat" not in exts:
                        continue
                    if host_of_doa4(stem) is None:
                        continue
                    if COSTUME_STEM.fullmatch(stem):
                        bodies[stem] = (afs.read(exts["tpr"]), afs.read(exts["cat"]))
                    elif HEAD_STEM.fullmatch(stem):
                        heads[stem] = (afs.read(exts["tpr"]), afs.read(exts["cat"]))
        return bodies, heads
    finally:
        source.close()


def _convert_worker(task):
    name, body_tpr, body_cat, head_tpr, head_cat, host, template_cat, stock_offsets = task
    try:
        xpr, cat, mcl, info = convert_doa4_costume(
            name, body_tpr, body_cat, head_tpr, head_cat, host, template_cat, stock_offsets
        )
        return name, xpr, cat, mcl, info, None
    except Exception:
        return name, None, None, None, None, traceback.format_exc()


def import_doa4(source_path, disc_dir, out_dir, *, only=None, jobs=4, stock_replacements=True):
    """Convert DOA4 costumes from `source_path` into offline `out_dir` mods."""
    require_numpy()
    out_dir = Path(out_dir)
    bodies, heads = collect_doa4_sources(source_path)
    if not bodies:
        print("No playable DOA4 costumes found in source.")
        return 1

    all_names = set(bodies.keys())
    planned = plan_doa4_layout(all_names, stock_replacements=stock_replacements)
    if only:
        wanted = {n.lower() for n in only}
        planned = [p for p in planned if p[0] in wanted]
    if not planned:
        print("No matching DOA4 costumes to import.")
        return 0

    templates, stock_offsets = load_stock_host_data(disc_dir, (host for _, host, _ in planned))
    tasks = []
    for name, host, _rel_stem in planned:
        body_tpr, body_cat = bodies[name]
        needs_head = 1 not in x360.lists(body_cat)[0]
        head_key = f"{name[:3]}aa"
        if needs_head:
            if head_key not in heads:
                raise KeyError(f"{name} requires head {head_key} which was not found in source")
            head_tpr, head_cat = heads[head_key]
        else:
            head_tpr, head_cat = None, None
        tasks.append((name, body_tpr, body_cat, head_tpr, head_cat, host, templates[host], stock_offsets[host]))

    if jobs <= 1 or len(tasks) <= 1:
        results = [_convert_worker(t) for t in tasks]
    else:
        with ProcessPoolExecutor(max_workers=min(jobs, len(tasks))) as pool:
            results = list(pool.map(_convert_worker, tasks))
    by_name = {r[0]: r[1:] for r in results}

    if not only:
        for name in all_names:
            old = out_dir / name
            if old.is_dir():
                shutil.rmtree(old)

    written, failed = 0, 0
    for name, host, rel_stem in planned:
        xpr, cat, mcl, info, err = by_name[name]
        if err is not None:
            failed += 1
            print(f"{name}: ERROR\n{err}", file=sys.stderr)
            continue
        dst = out_dir / name / rel_stem
        write_if_changed(dst.with_suffix(".xpr"), xpr)
        write_if_changed(dst.with_suffix(".cat"), cat)
        mcl_path = dst.with_suffix(".mcl")
        if mcl:
            write_if_changed(mcl_path, mcl)
        elif mcl_path.is_file():
            mcl_path.unlink()
        written += 1
        mcl_note = f", {len(mcl)} mcl" if mcl else ""
        print(f"{name}: {host} -> {rel_stem.as_posix()} ({info['xpr']} xpr, {info['cat']} cat{mcl_note})")
    print(f"Imported {written} DOA4 costume(s) into {out_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="DOA4 ISO, extracted disc folder, or .tpr/.cat folder")
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--only", nargs="+", help="convert only these DOA4 costume stems (e.g. kas06 kor01)")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    parser.add_argument("--no-stock-replacements", action="store_true",
                        help="skip DOA4 remakes of stock DOA2U outfits (rNN offline replacements)")
    args = parser.parse_args(argv)

    try:
        return import_doa4(
            args.source,
            args.disc,
            args.out,
            only=args.only,
            jobs=args.jobs,
            stock_replacements=not args.no_stock_replacements,
        )
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA4 costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
