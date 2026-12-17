#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 4 costumes from your own DOA4 disc into DOA2U's mods/ folder.

Reads XPR2 (.tpr) and CAT files straight from a Dead or Alive 4 Xbox 360 ISO,
extracted disc folder (chrone.afs, chrtwo.afs, chrthree.afs), or a local folder
of .tpr/.cat pairs, adapts each fighter's skeleton and eye-bone pivot to DOA2U's
stock templates in private/play-disc/DOA2/datahdd2.afs, and writes mod
additions into mods/<costume>/costumes/<fighter>/{slot,sGG_C,rNN}.{xpr,cat,mcl}.

Requires a built DOA2U disc in --disc (private/play-disc) and numpy
(`pip install numpy`; plus optional `Pillow>=11.2.1` if any costume exceeds
8 MiB and requires compressed texture downscaling). Nothing written into mods/ may be committed.

    python tools/import_doa4_costumes.py path/to/doa4.iso
    python tools/import_doa4_costumes.py path/to/doa4.iso --only kas06 kor01
    python tools/import_doa4_costumes.py path/to/doa4.iso --no-stock-replacements
"""
import argparse
import json
import os
from pathlib import Path
import re
import struct
import sys
import traceback

from costume_doa4 import convert_doa4_costume, tag8_skeleton
from costume_doa4_rig import load_stock_host_data
import costume_doa4_x360 as x360
from costume_format import (
    ALL_FIGHTERS,
    AfsReader,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    active_costume_keys_in,
    allocate_primary_slot,
    extra_pair_counts_in,
    find_mod_primary_slots,
    next_slots_in,
    occupied_slots_in,
    publish_mod_files,
    require_numpy,
    run_parallel,
    safe_mod_dir,
)
from disc_source import detect, open_source

ROOT = Path(__file__).resolve().parents[1]
DOA4_ARCHIVES = ("chrone.afs", "chrtwo.afs", "chrthree.afs")
COSTUME_STEM = re.compile(r"^[a-z]{3}[0-9]{2}$")
HEAD_STEM = re.compile(r"^[a-z]{3}aa$")
RECEIPT_NAME = ".doa4-costumes.json"

# DOA4 remakes of outfits already present in stock DOA2U -> stock replacements
# (costumes/<cc>/r<raw_id>.{xpr,cat,mcl}); active files are hashed into the online mod digest.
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


def host_of_doa4(name, *, include_christie=False):
    """Map a DOA4 costume stem (e.g. 'hyt01', 'kas06', or 'cri00') to its DOA2U host, or None."""
    prefix = name[:3].lower()
    if prefix == "hyt":
        return "ein"
    if include_christie and prefix == "cri":
        return "cri"
    return prefix if prefix in FIGHTERS else None


def plan_doa4_layout(
    names,
    *,
    existing_next_slots=None,
    existing_occupied_slots=None,
    existing_pair_counts=None,
    existing_mod_slots=None,
    preserve_primary_slots=None,
    existing_active_keys=None,
    stock_replacements=True,
    include_christie=False,
):
    """Assign (name, host, relative_stem) for all playable DOA2U-fighter DOA4 costumes."""
    playable = []
    for raw in sorted(set(n.lower() for n in names)):
        host = host_of_doa4(raw, include_christie=include_christie)
        if host is None:
            continue
        if not stock_replacements and raw in STOCK_REPLACEMENT_OF:
            continue
        playable.append((raw, host))

    counts = dict(existing_next_slots or {})
    if existing_occupied_slots is not None:
        occupied = {c: set(slots) for c, slots in existing_occupied_slots.items()}
    else:
        occupied = {c: set(range(min(n, MAX_EXTRA_SLOTS))) for c, n in counts.items()}
    if existing_pair_counts is not None:
        pair_counts = dict(existing_pair_counts)
    else:
        pair_counts = {c: len(slots) for c, slots in occupied.items()}
    mod_slots = {k.lower(): v for k, v in (existing_mod_slots or {}).items()}
    preserve = {k.lower(): v for k, v in (preserve_primary_slots or {}).items()}
    active_keys = set(existing_active_keys or ())
    other_primaries = set(mod_slots.values())

    def reserve_pair(host, char_id):
        used = pair_counts.get(char_id, 0)
        if used >= MAX_EXTRA_SLOTS:
            raise ValueError(
                f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra costume pairs"
            )
        pair_counts[char_id] = used + 1

    base_slots = dict(mod_slots)
    primaries = [
        (name, host) for name, host in playable
        if name not in VARIANT_OF and name not in STOCK_VARIANT_OF and name not in STOCK_REPLACEMENT_OF
    ]
    # Reserve valid preserved primary rows first so new primaries never steal them.
    assigned_slots = {}
    for name, host in primaries:
        char_id, _ = ALL_FIGHTERS[host]
        kept = preserve.get(name)
        if kept is not None and kept[0] == char_id and 0 <= kept[1] < MAX_EXTRA_SLOTS:
            target_stem = f"{kept[1]:02d}"
            if (kept in other_primaries or (char_id, target_stem) in active_keys
                    or kept[1] in assigned_slots.get(char_id, ())):
                raise ValueError(
                    f"{name}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
                )
            occupied.setdefault(char_id, set()).add(kept[1])
            assigned_slots.setdefault(char_id, set()).add(kept[1])
            base_slots[name] = kept

    planned = []
    # Primary rows first so Left/Right variants can resolve their parent's slot.
    for name, host in primaries:
        char_id, _ = ALL_FIGHTERS[host]
        reserve_pair(host, char_id)
        if name in base_slots and name not in mod_slots:
            slot = base_slots[name][1]
        else:
            slot = allocate_primary_slot(counts, occupied, char_id)
            while slot is not None and (char_id, f"{slot:02d}") in active_keys:
                slot = allocate_primary_slot(counts, occupied, char_id)
            if slot is None:
                raise ValueError(f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra slots")
            base_slots[name] = (char_id, slot)
        planned.append((name, host, Path("costumes", f"{char_id:02d}", f"{slot:02d}")))

    for name, host in playable:
        char_id, _ = ALL_FIGHTERS[host]
        if name in STOCK_REPLACEMENT_OF:
            raw_id = STOCK_REPLACEMENT_OF[name]
            target_stem = f"r{raw_id:02d}"
            if (char_id, target_stem) in active_keys:
                raise ValueError(
                    f"{name}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
                )
            planned.append((name, host, Path("costumes", f"{char_id:02d}", target_stem)))
        elif name in STOCK_VARIANT_OF:
            stock_group, col = STOCK_VARIANT_OF[name]
            target_stem = f"s{stock_group:02d}_{col}"
            if (char_id, target_stem) in active_keys:
                raise ValueError(
                    f"{name}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
                )
            reserve_pair(host, char_id)
            planned.append((name, host, Path("costumes", f"{char_id:02d}", target_stem)))
        elif name in VARIANT_OF:
            parent, col = VARIANT_OF[name]
            if parent not in base_slots:
                raise ValueError(f"variant {name} references missing parent {parent}")
            parent_char, slot = base_slots[parent]
            if parent_char != char_id or not (0 <= slot < MAX_EXTRA_SLOTS):
                raise ValueError(
                    f"variant {name} parent {parent} belongs to fighter {parent_char:02d} slot {slot}, "
                    f"expected fighter {char_id:02d}"
                )
            target_stem = f"{slot:02d}_{col}"
            if (parent_char, target_stem) in active_keys:
                raise ValueError(
                    f"{name}: target costumes/{parent_char:02d}/{target_stem} conflicts with another active mod"
                )
            reserve_pair(host, parent_char)
            planned.append((name, host, Path("costumes", f"{parent_char:02d}", target_stem)))

    seen = set()
    for name, _host, rel_stem in planned:
        if rel_stem in seen:
            raise ValueError(f"duplicate target stem {rel_stem} for {name}")
        seen.add(rel_stem)
    return planned


def _body_needs_head(body_cat):
    try:
        return 1 not in x360.lists(body_cat)[0]
    except (ValueError, struct.error, IndexError):
        return True


def collect_doa4_sources(source_path, *, include_christie=False, only=None):
    """Load playable DOA4 costume bodies and needed heads as {stem: (tpr_bytes, cat_bytes)}.

    When `only` is provided, only the requested body stems are read. Separate
    `<prefix>aa` heads are read only when at least one selected body omits bone 1.
    """
    wanted = {n.lower() for n in only} if only is not None else None
    path = Path(source_path)
    # Plain folder of .tpr/.cat files (e.g. manually extracted costumes).
    if path.is_dir() and any(path.glob("*.tpr")) and not (path / "chrone.afs").is_file():
        bodies, heads, head_paths = {}, {}, {}
        for tpr in sorted(path.glob("*.tpr"), key=lambda p: p.stem.lower()):
            cat = tpr.with_suffix(".cat")
            if not cat.is_file():
                continue
            stem = tpr.stem.lower()
            if COSTUME_STEM.fullmatch(stem) and host_of_doa4(stem, include_christie=include_christie) is not None:
                if wanted is None or stem in wanted:
                    bodies[stem] = (tpr.read_bytes(), cat.read_bytes())
            elif HEAD_STEM.fullmatch(stem) and host_of_doa4(stem, include_christie=include_christie) is not None:
                head_paths[stem] = (tpr, cat)
        needed_heads = {f"{stem[:3]}aa" for stem, (_t, cat_bytes) in bodies.items() if _body_needs_head(cat_bytes)}
        for stem in sorted(needed_heads):
            pair = head_paths.get(stem)
            if pair is None:
                continue
            try:
                heads[stem] = (pair[0].read_bytes(), pair[1].read_bytes())
            except OSError:
                pass
        return bodies, heads

    source = open_source(str(source_path))
    try:
        if detect(source) != "doa4":
            raise ValueError("Choose a Dead or Alive 4 ISO, extracted disc folder, or .tpr/.cat folder")
        bodies, heads, head_entries = {}, {}, {}
        for arc in DOA4_ARCHIVES:
            with AfsReader.open_disc(source, arc) as afs:
                for stem, tpr_i, cat_i in afs.iter_pairs("tpr", "cat"):
                    if host_of_doa4(stem, include_christie=include_christie) is None:
                        continue
                    if COSTUME_STEM.fullmatch(stem):
                        if wanted is None or stem in wanted:
                            bodies[stem] = (afs.read(tpr_i), afs.read(cat_i))
                    elif HEAD_STEM.fullmatch(stem):
                        head_entries[stem] = (arc, tpr_i, cat_i)
        needed_heads = {f"{stem[:3]}aa" for stem, (_t, cat_bytes) in bodies.items() if _body_needs_head(cat_bytes)}
        by_arc = {}
        for stem in sorted(needed_heads):
            entry = head_entries.get(stem)
            if entry is not None:
                by_arc.setdefault(entry[0], []).append((stem, entry[1], entry[2]))
        for arc, items in by_arc.items():
            with AfsReader.open_disc(source, arc) as afs:
                for stem, tpr_i, cat_i in items:
                    try:
                        heads[stem] = (afs.read(tpr_i), afs.read(cat_i))
                    except (OSError, ValueError):
                        pass
        return bodies, heads
    finally:
        source.close()


def _primary_installed(out_dir, parent_name, parent_rel_stem):
    dst = safe_mod_dir(out_dir, parent_name) / parent_rel_stem
    return dst.with_suffix(".xpr").is_file() and dst.with_suffix(".cat").is_file()


def _publish_mod_dir(out_dir, name, rel_stem, xpr, cat, mcl):
    """Stage and swap one DOA4 costume mod's files into `out_dir/name`."""
    mod_dir = safe_mod_dir(out_dir, name)
    new_files = {
        rel_stem.with_suffix(".xpr"): xpr,
        rel_stem.with_suffix(".cat"): cat,
    }
    if mcl:
        new_files[rel_stem.with_suffix(".mcl")] = mcl
    new_rel_set = {p.as_posix().lower() for p in new_files}
    remove = []
    costumes_dir = mod_dir / "costumes"
    if costumes_dir.is_dir():
        for existing in sorted(costumes_dir.rglob("*")):
            if existing.is_file() and existing.suffix.lower() in (".xpr", ".cat", ".mcl"):
                rel = existing.relative_to(mod_dir)
                if rel.as_posix().lower() not in new_rel_set:
                    remove.append(rel)
    publish_mod_files(out_dir, name, new_files, remove_paths=remove)


def _convert_worker(task):
    name, body_tpr, body_cat, head_pair, host, template_cat, stock_offsets, christie_skeleton = task
    try:
        needs_head = 1 not in x360.lists(body_cat)[0]
        if needs_head:
            if head_pair is None:
                raise KeyError(f"{name} requires head {name[:3]}aa which was not found in source")
            head_tpr, head_cat = head_pair
        else:
            head_tpr, head_cat = None, None
        xpr, cat, mcl, notes = convert_doa4_costume(
            name,
            body_tpr,
            body_cat,
            head_tpr,
            head_cat,
            host,
            template_cat,
            stock_offsets,
            christie_skeleton=christie_skeleton,
        )
        return name, xpr, cat, mcl, notes, None
    except Exception:
        return name, None, None, None, None, traceback.format_exc()


def _christie_skeleton_path(disc_dir, christie_dir=None):
    base = Path(christie_dir) if christie_dir is not None else Path(disc_dir).parent / "christie"
    return base / "cos00.cat"


def _remove_stale_costumes(out_dir, name):
    mod_dir = safe_mod_dir(out_dir, name)
    costumes_dir = mod_dir / "costumes"
    if not costumes_dir.is_dir():
        return
    stale = [
        p.relative_to(mod_dir)
        for p in sorted(costumes_dir.rglob("*"))
        if p.is_file() and p.suffix.lower() in (".xpr", ".cat", ".mcl")
    ]
    if stale:
        publish_mod_files(out_dir, name, {}, remove_paths=stale)


def import_doa4(source_path, disc_dir, out_dir, *, only=None, jobs=4, stock_replacements=True, christie_dir=None):
    """Convert DOA4 costumes from `source_path` into `out_dir` mods."""
    require_numpy()
    out_dir = Path(out_dir)
    christie_cat = _christie_skeleton_path(disc_dir, christie_dir)
    want_christie = only is None or any(n.lower().startswith("cri") for n in only)
    christie_skeleton = tag8_skeleton(christie_cat.read_bytes()) if want_christie and christie_cat.is_file() else None
    include_christie = christie_skeleton is not None

    all_primary = find_mod_primary_slots(out_dir)

    def _has_valid_installed_primary(parent_name, expected_char):
        inst = all_primary.get(parent_name)
        if inst is None or inst[0] != expected_char or not (0 <= inst[1] < MAX_EXTRA_SLOTS):
            return False
        return _primary_installed(out_dir, parent_name, Path("costumes", f"{expected_char:02d}", f"{inst[1]:02d}"))

    if only:
        wanted = {n.lower() for n in only}
        for name in list(wanted):
            if name in VARIANT_OF:
                parent, _col = VARIANT_OF[name]
                host = host_of_doa4(name, include_christie=include_christie)
                expected_char = ALL_FIGHTERS[host][0] if host is not None else -1
                if parent not in wanted and not _has_valid_installed_primary(parent, expected_char):
                    wanted.add(parent)
        bodies, heads = collect_doa4_sources(source_path, include_christie=include_christie, only=wanted)
    else:
        bodies, heads = collect_doa4_sources(source_path, include_christie=include_christie)
    if not bodies:
        print("No playable DOA4 costumes found in source.")
        return 1

    all_names = set(bodies.keys())

    # Apply --only (and auto-pull missing required primaries) BEFORE reserving
    # capacity so unselected costumes never fail a filtered run on a full fighter.
    if only:
        selected = {n for n in all_names if n in wanted}
        ignore_mods = selected
    else:
        selected = all_names
        ignore_mods = all_names

    existing_next = next_slots_in(out_dir, ignore_mods=ignore_mods)
    existing_occ = occupied_slots_in(out_dir, ignore_mods=ignore_mods)
    existing_pairs = extra_pair_counts_in(out_dir, ignore_mods=ignore_mods)
    existing_keys = active_costume_keys_in(out_dir, ignore_mods=ignore_mods)
    installed_primaries = {k: v for k, v in all_primary.items() if k not in ignore_mods}
    preserve_primaries = {k: v for k, v in all_primary.items() if k in ignore_mods}

    planned = plan_doa4_layout(
        selected,
        existing_next_slots=existing_next,
        existing_occupied_slots=existing_occ,
        existing_pair_counts=existing_pairs,
        existing_mod_slots=installed_primaries,
        preserve_primary_slots=preserve_primaries,
        existing_active_keys=existing_keys,
        stock_replacements=stock_replacements,
        include_christie=include_christie,
    )
    plan_by_name = {name: (name, host, rel_stem) for name, host, rel_stem in planned}
    if not planned:
        if not only:
            for name in all_names:
                _remove_stale_costumes(out_dir, name)
        print("No matching DOA4 costumes to import.")
        return 0

    stock_hosts = {("kor" if host == "cri" else host) for _, host, _ in planned}
    templates, stock_offsets = load_stock_host_data(disc_dir, stock_hosts)
    tasks = []
    for name, host, _rel_stem in planned:
        body_tpr, body_cat = bodies[name]
        head_pair = heads.get(f"{name[:3]}aa")
        tmpl_host = "kor" if host == "cri" else host
        tasks.append((
            name,
            body_tpr,
            body_cat,
            head_pair,
            host,
            templates[tmpl_host],
            None if host == "cri" else stock_offsets[host],
            christie_skeleton if host == "cri" else None,
        ))

    by_name = {r[0]: r[1:] for r in run_parallel(_convert_worker, tasks, jobs)}

    written, failed = 0, 0
    failed_names = set()
    planned_names = {name for name, _, _ in planned}
    for name, host, rel_stem in planned:
        xpr, cat, mcl, notes, err = by_name[name]
        if err is not None:
            failed += 1
            failed_names.add(name)
            print(f"{name}: ERROR\n{err}", file=sys.stderr)
            continue
        if name in VARIANT_OF:
            parent, _col = VARIANT_OF[name]
            if parent in plan_by_name:
                parent_rel = plan_by_name[parent][2]
            else:
                pc, ps = installed_primaries[parent]
                parent_rel = Path("costumes", f"{pc:02d}", f"{ps:02d}")
            if parent in failed_names or not _primary_installed(out_dir, parent, parent_rel):
                failed += 1
                failed_names.add(name)
                print(
                    f"{name}: ERROR: required primary costume {parent} is not installed",
                    file=sys.stderr,
                )
                continue
        try:
            _publish_mod_dir(out_dir, name, rel_stem, xpr, cat, mcl)
        except OSError as error:
            failed += 1
            failed_names.add(name)
            print(f"{name}: ERROR: {error}", file=sys.stderr)
            continue
        written += 1
        mcl_note = f", {len(mcl)} mcl" if mcl else ""
        extra_note = f" [{'; '.join(notes)}]" if notes else ""
        print(f"{name}: {host} -> {rel_stem.as_posix()} ({len(xpr)} xpr, {len(cat)} cat{mcl_note}){extra_note}")
    if not only and failed == 0:
        for name in all_names - planned_names:
            _remove_stale_costumes(out_dir, name)
        out_dir.mkdir(parents=True, exist_ok=True)
        (out_dir / RECEIPT_NAME).write_text(
            json.dumps({"christie": include_christie}) + "\n", encoding="utf-8", newline="\n"
        )
    print(f"Imported {written} DOA4 costume(s) into {out_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source", help="DOA4 ISO, extracted disc folder, or .tpr/.cat folder")
    parser.add_argument("--disc", default=str(ROOT / "private" / "play-disc"),
                        help="built DOA2U disc folder (default: private/play-disc)")
    parser.add_argument("--out", default=str(ROOT / "mods"), help="mods output directory (default: mods/)")
    parser.add_argument("--christie-dir", help="imported Christie folder (default: <disc>/../christie)")
    parser.add_argument("--only", nargs="+", help="convert only these DOA4 costume stems (e.g. kas06 kor01)")
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1), help="parallel worker count")
    parser.add_argument("--no-stock-replacements", action="store_true",
                        help="skip DOA4 remakes of stock DOA2U outfits (rNN stock replacements)")
    args = parser.parse_args(argv)

    try:
        return import_doa4(
            args.source,
            args.disc,
            args.out,
            only=args.only,
            jobs=args.jobs,
            stock_replacements=not args.no_stock_replacements,
            christie_dir=args.christie_dir,
        )
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA4 costume import failed: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
