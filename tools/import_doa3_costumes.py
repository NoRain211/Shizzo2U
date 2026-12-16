#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 3 costumes into DOA2U's offline mods/ folder.

Supports three sources:
  1. Default (no source flag): converts the DOA3 Booster Pack costumes already
     shipped on your built DOA2U disc (private/play-disc/DOA2/datadvd.afs) into
     mods/doa3-<name>/costumes/<fighter>/<slot>.{xpr,cat}.
  2. --doa3 <iso-or-dir>: converts fighter costumes from your own DOA3 ISO or
     extracted disc (loadfile.afs) into mods/<name>/costumes/.
  3. --folder <dir>: converts a folder of DOA3 .xpr/.cat costume pairs into
     mods/<name>/costumes/.

Requires a built DOA2U disc in --disc (private/play-disc) for each fighter's
stock template and eye-bone alignment target, plus numpy (`pip install numpy`).
Nothing written into mods/ may be committed.

    python tools/import_doa3_costumes.py
    python tools/import_doa3_costumes.py --doa3 path/to/doa3.iso --only kas05
    python tools/import_doa3_costumes.py --folder path/to/doa3-pack --name my-doa3-pack
"""
import argparse
from concurrent.futures import ProcessPoolExecutor
import os
from pathlib import Path
import re
import shutil
import sys
import traceback

from costume_doa3 import convert_doa3_pair, require_numpy
from costume_format import (
    AfsReader,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    decrypt_doa2u,
    find_mod_primary_slots,
    host_of_doa3,
    next_slots_in,
    write_if_changed,
)
from disc_source import detect, open_source

ROOT = Path(__file__).resolve().parents[1]
BOOSTER_PATTERN = re.compile(r"^[a-z]{3}a[012]$")

# DOA3 Booster Pack costumes already present in stock DOA2U.
BOOSTER_STOCK_DUPES = frozenset({
    "doa3-kasa0",  # Kasumi navy sailor (stock kas04)
    "doa3-kasa1",  # Kasumi navy sailor hair variant (stock kas04)
    "doa3-kora0",  # Hitomi blue crest shirt (stock kor03)
    "doa3-kora1",  # Hitomi orange crest shirt (stock kor04)
    "doa3-kora2",  # Hitomi teal top (stock kor05)
    "doa3-leia1",  # Lei Fang black leather (stock lei07)
    "doa3-sama0",  # Bayman diver suit (stock bay05)
})

# DOA3 Booster Pack recolors of stock DOA2U outfits -> stock-row variants s<gg>_<col>.
BOOSTER_STOCK_VARIANTS = {
    "doa3-ayaa0": (3, 0),  # blue school blazer -> Ayane stock group 3
    "doa3-ayaa1": (3, 1),  # red vest school uniform -> Ayane stock group 3
    "doa3-gena0": (0, 0),  # white-silk tiger robe -> Gen Fu stock group 0
    "doa3-jana0": (4, 0),  # white waiter vest -> Jann Lee stock group 4
}


def plan_booster_layout(stems, existing_next_slots=None, existing_mod_slots=None, include_duplicates=False):
    """Assign (mod_name, host, relative_stem, source_stem) for DOA3 Booster Pack costumes.

    `stems` is an iterable of lowercase DOA3 Booster stems (e.g. 'ayaa0', 'baya1').
    When DOA4's `leo03` is present in `existing_mod_slots`, `doa3-baya0` is skipped
    as a duplicate and `doa3-baya1` attaches as `leo03`'s Left/Right variant.
    Otherwise `doa3-baya0` takes a primary row and `doa3-baya1` attaches to it.
    """
    next_slot = dict(existing_next_slots or {})
    mod_slots = {k.lower(): v for k, v in (existing_mod_slots or {}).items()}
    has_doa4_leo03 = "leo03" in mod_slots

    items = []
    for raw in sorted(set(s.lower() for s in stems)):
        host = host_of_doa3(raw)
        if host is None:
            continue
        mod_name = f"doa3-{raw}"
        if not include_duplicates:
            if mod_name in BOOSTER_STOCK_DUPES:
                continue
            if mod_name == "doa3-baya0" and has_doa4_leo03:
                continue
        items.append((mod_name, host, raw))

    variant_of = {}
    if has_doa4_leo03:
        variant_of["doa3-baya1"] = ("leo03", 1)
    elif any(m == "doa3-baya0" for m, _, _ in items):
        variant_of["doa3-baya1"] = ("doa3-baya0", 1)

    base_slots = dict(mod_slots)
    planned = []
    # Primary rows first so variants can resolve their parent's slot.
    for mod_name, host, raw in items:
        if mod_name in BOOSTER_STOCK_VARIANTS or mod_name in variant_of:
            continue
        char_id, _ = FIGHTERS[host]
        slot = next_slot.get(char_id, 0)
        if slot >= MAX_EXTRA_SLOTS:
            raise ValueError(f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra slots")
        next_slot[char_id] = slot + 1
        base_slots[mod_name] = (char_id, slot)
        planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", f"{slot:02d}"), raw))

    for mod_name, host, raw in items:
        if mod_name in BOOSTER_STOCK_VARIANTS:
            stock_group, col = BOOSTER_STOCK_VARIANTS[mod_name]
            char_id, _ = FIGHTERS[host]
            planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", f"s{stock_group:02d}_{col}"), raw))
        elif mod_name in variant_of:
            parent, col = variant_of[mod_name]
            char_id, slot = base_slots[parent]
            planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", f"{slot:02d}_{col}"), raw))

    return planned


def load_stock_templates(disc_dir, hosts):
    """Read and decrypt `<host>00.{xpr,cat}` templates from DOA2U's datahdd2.afs."""
    hdd2 = Path(disc_dir) / "DOA2" / "datahdd2.afs"
    if not hdd2.is_file():
        raise FileNotFoundError(f"{hdd2} not found; build the DOA2U game first")
    templates = {}
    with AfsReader.open_file(hdd2) as afs:
        for host in sorted(set(hosts)):
            xpr_name = f"{host}00.xpr"
            cat_name = f"{host}00.cat"
            templates[host] = (
                decrypt_doa2u(xpr_name, afs.read_named(xpr_name)),
                decrypt_doa2u(cat_name, afs.read_named(cat_name)),
            )
    return templates


def _convert_worker(task):
    label, src_xpr, src_cat, stock_xpr, stock_cat, allow_big_xpr = task
    try:
        out_xpr, out_cat = convert_doa3_pair(
            src_xpr, src_cat, stock_xpr, stock_cat, allow_big_xpr=allow_big_xpr
        )
        return label, out_xpr, out_cat, None
    except Exception:
        return label, None, None, traceback.format_exc()


def _run_conversions(tasks, jobs):
    if jobs <= 1 or len(tasks) <= 1:
        return [_convert_worker(t) for t in tasks]
    with ProcessPoolExecutor(max_workers=min(jobs, len(tasks))) as pool:
        return list(pool.map(_convert_worker, tasks))


def import_booster(disc_dir, out_dir, *, only=None, jobs=4, include_duplicates=False):
    """Convert DOA3 Booster Pack costumes from DOA2U's datadvd.afs into `out_dir`."""
    require_numpy()
    disc_dir = Path(disc_dir)
    out_dir = Path(out_dir)
    dvd = disc_dir / "DOA2" / "datadvd.afs"
    if not dvd.is_file():
        raise FileNotFoundError(f"{dvd} not found; build the DOA2U game first")

    raw_pairs = {}
    with AfsReader.open_file(dvd) as afs:
        stems_by_ext = {}
        for idx, name in enumerate(afs.names):
            if not name:
                continue
            low = name.lower()
            if not low.endswith((".xpr", ".cat")):
                continue
            stem, ext = low[:-4], low[-3:]
            if BOOSTER_PATTERN.fullmatch(stem):
                stems_by_ext.setdefault(stem, {})[ext] = idx
        for stem, exts in sorted(stems_by_ext.items()):
            if "xpr" in exts and "cat" in exts:
                raw_pairs[stem] = (afs.read(exts["xpr"]), afs.read(exts["cat"]))

    booster_mod_names = {f"doa3-{s}" for s in raw_pairs}
    # Ignore previously installed booster folders when choosing slots so re-imports are idempotent.
    existing_next = next_slots_in(out_dir, ignore_mods=booster_mod_names)
    existing_mods = find_mod_primary_slots(out_dir)
    for m in booster_mod_names:
        existing_mods.pop(m, None)

    planned = plan_booster_layout(
        raw_pairs.keys(),
        existing_next_slots=existing_next,
        existing_mod_slots=existing_mods,
        include_duplicates=include_duplicates,
    )
    if only:
        wanted = {n.lower() for n in only}
        planned = [p for p in planned if p[0] in wanted or p[3] in wanted]
    if not planned:
        print("No matching DOA3 Booster Pack costumes to import.")
        return 0

    templates = load_stock_templates(disc_dir, (host for _, host, _, _ in planned))
    tasks = [
        (mod_name, raw_pairs[raw][0], raw_pairs[raw][1], templates[host][0], templates[host][1], False)
        for mod_name, host, _, raw in planned
    ]
    results = {label: (xpr, cat, err) for label, xpr, cat, err in _run_conversions(tasks, jobs)}

    if not only:
        for mod_name in booster_mod_names:
            old = out_dir / mod_name
            if old.is_dir():
                shutil.rmtree(old)

    written, failed = 0, 0
    for mod_name, host, rel_stem, raw in planned:
        out_xpr, out_cat, err = results[mod_name]
        if err is not None:
            failed += 1
            print(f"{mod_name}: ERROR\n{err}", file=sys.stderr)
            continue
        dst = out_dir / mod_name / rel_stem
        write_if_changed(dst.with_suffix(".xpr"), out_xpr)
        write_if_changed(dst.with_suffix(".cat"), out_cat)
        written += 1
        print(f"{mod_name}: {host} -> {rel_stem.as_posix()} ({len(out_xpr)} xpr, {len(out_cat)} cat)")
    print(f"Imported {written} DOA3 Booster Pack costume(s) into {out_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def import_pairs(pairs, mod_name, disc_dir, out_dir, *, jobs=4):
    """Convert arbitrary DOA3 (stem, host, xpr_bytes, cat_bytes) pairs into `mods/<mod_name>/costumes/`."""
    require_numpy()
    out_dir = Path(out_dir)
    if not pairs:
        print(f"No playable DOA3 costume pairs found for {mod_name}.")
        return 0

    next_slot = next_slots_in(out_dir, ignore_mods=(mod_name,))
    templates = load_stock_templates(disc_dir, (host for _, host, _, _ in pairs))
    tasks = [
        (stem, xpr, cat, templates[host][0], templates[host][1], True)
        for stem, host, xpr, cat in pairs
    ]
    results = _run_conversions(tasks, jobs)

    mod_dir = out_dir / mod_name
    if mod_dir.is_dir():
        shutil.rmtree(mod_dir)

    written, failed = 0, 0
    for (stem, host, _, _), (_label, out_xpr, out_cat, err) in zip(pairs, results):
        if err is not None:
            failed += 1
            print(f"{stem}: ERROR\n{err}", file=sys.stderr)
            continue
        char_id, _ = FIGHTERS[host]
        slot = next_slot.get(char_id, 0)
        if slot >= MAX_EXTRA_SLOTS:
            failed += 1
            print(f"{stem}: fighter {host} ({char_id:02d}) has no free extra slots (limit {MAX_EXTRA_SLOTS})", file=sys.stderr)
            continue
        next_slot[char_id] = slot + 1
        rel_stem = Path("costumes", f"{char_id:02d}", f"{slot:02d}")
        dst = mod_dir / rel_stem
        write_if_changed(dst.with_suffix(".xpr"), out_xpr)
        write_if_changed(dst.with_suffix(".cat"), out_cat)
        written += 1
        print(f"{stem}: {host} -> {mod_name}/{rel_stem.as_posix()} ({len(out_xpr)} xpr, {len(out_cat)} cat)")
    print(f"Imported {written} DOA3 costume(s) into {mod_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def collect_folder_pairs(folder, only=None):
    """Collect (stem, host, xpr_bytes, cat_bytes) pairs from a host directory."""
    folder = Path(folder)
    if not folder.is_dir():
        raise FileNotFoundError(f"folder not found: {folder}")
    wanted = {n.lower() for n in only} if only else None
    pairs = []
    for xpr_path in sorted(folder.rglob("*.xpr"), key=lambda p: p.stem.lower()):
        cat_path = xpr_path.with_suffix(".cat")
        if not cat_path.is_file():
            continue
        stem = xpr_path.stem.lower()
        if wanted is not None and stem not in wanted:
            continue
        host = host_of_doa3(stem)
        if host is None:
            continue
        pairs.append((stem, host, xpr_path.read_bytes(), cat_path.read_bytes()))
    return pairs


def collect_doa3_disc_pairs(source_path, only=None):
    """Collect (stem, host, xpr_bytes, cat_bytes) pairs from a DOA3 ISO or extracted disc."""
    source = open_source(str(source_path))
    try:
        if detect(source) != "doa3":
            raise ValueError("Choose a Dead or Alive 3 ISO or extracted disc folder")
        wanted = {n.lower() for n in only} if only else None
        pairs = []
        with AfsReader.open_disc(source, "loadfile.afs") as afs:
            by_stem = {}
            for idx, name in enumerate(afs.names):
                if not name:
                    continue
                low = name.lower()
                if low.endswith((".xpr", ".cat")):
                    by_stem.setdefault(low[:-4], {})[low[-3:]] = idx
            for stem, exts in sorted(by_stem.items()):
                if "xpr" not in exts or "cat" not in exts:
                    continue
                if wanted is not None and stem not in wanted:
                    continue
                host = host_of_doa3(stem)
                if host is None:
                    continue
                pairs.append((stem, host, afs.read(exts["xpr"]), afs.read(exts["cat"])))
        return pairs
    finally:
        source.close()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    source_group = parser.add_mutually_exclusive_group()
    source_group.add_argument("--doa3", help="DOA3 Xbox ISO or extracted disc folder (reads loadfile.afs)")
    source_group.add_argument("--folder", help="folder containing DOA3 .xpr/.cat costume pairs")
    parser.add_argument("--name", help="mod folder name under --out for --doa3 or --folder imports")
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--only", nargs="+", help="convert only these costume stems")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    parser.add_argument("--include-duplicates", action="store_true",
                        help="also import DOA3 Booster costumes that duplicate stock DOA2U or DOA4 outfits")
    args = parser.parse_args(argv)

    try:
        if args.folder:
            mod_name = args.name or Path(args.folder).resolve().name
            pairs = collect_folder_pairs(args.folder, only=args.only)
            return import_pairs(pairs, mod_name, args.disc, args.out, jobs=args.jobs)
        if args.doa3:
            mod_name = args.name or "doa3-disc"
            pairs = collect_doa3_disc_pairs(args.doa3, only=args.only)
            return import_pairs(pairs, mod_name, args.disc, args.out, jobs=args.jobs)
        return import_booster(
            args.disc, args.out, only=args.only, jobs=args.jobs,
            include_duplicates=args.include_duplicates,
        )
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA3 costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
