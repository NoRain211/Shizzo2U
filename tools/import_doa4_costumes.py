#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Import Dead or Alive 4 costumes from your own DOA4 disc into DOA2U's mods/ folder.

Reads XPR2 (.tpr) and CAT files straight from a Dead or Alive 4 Xbox 360 ISO,
extracted disc folder (chrone.afs, chrtwo.afs, chrthree.afs), or a local folder
of .tpr/.cat pairs, adapts each fighter's skeleton and eye-bone pivot to DOA2U's
stock templates in private/play-disc/DOA2/datahdd2.afs, and writes mod
additions into mods/<costume>/costumes/<fighter>/{slot,sGG_C}.{xpr,cat,mcl}. Kasumi's and Lei Fang's
other hairstyles go beside them (h1..h3); the game loads those that fit after every costume.

Requires a built DOA2U disc in --disc (private/play-disc) and numpy
(`pip install numpy`; plus optional `Pillow>=11.2.1` if any costume exceeds
8 MiB and requires compressed texture downscaling). Nothing written into mods/ may be committed.

    python tools/import_doa4_costumes.py path/to/doa4.iso
    python tools/import_doa4_costumes.py path/to/doa4.iso --only kas06 kor01
"""
import argparse
import json
from itertools import takewhile
import os
from pathlib import Path
import re
import struct
import sys
import traceback

from costume_doa4 import convert_doa4_costume, load_stock_effect_packs, load_stock_shadow_prisms, tag8_skeleton
from costume_doa4_rig import load_stock_host_data
import costume_doa4_x360 as x360
from costume_format import (
    ALL_FIGHTERS,
    AfsReader,
    DOA4_MANIFEST,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    active_costume_keys_in,
    allocate_primary_slot,
    doa4_listed_stems,
    extra_pair_counts_in,
    find_mod_primary_slots,
    find_mod_stock_slots,
    next_slots_in,
    occupied_slots_in,
    publish_mod_files,
    require_numpy,
    run_parallel,
    safe_mod_dir,
)
from disc_source import detect, open_source
from game_process import PACKAGES_EXIT, RUNNING_EXIT, refuse_if_running

ROOT = Path(__file__).resolve().parents[1]
DOA4_ARCHIVES = ("chrone.afs", "chrtwo.afs", "chrthree.afs")
COSTUME_STEM = re.compile(r"^[a-z]{3}[0-9]{2}$")
HEAD_STEM = re.compile(r"^[a-z]{3}aa$")
RECEIPT_NAME = ".doa4-costumes.json"
RECEIPT_LAYOUT = 7
MAX_STOCK_EXTRAS = 8  # Matches extra_costumes.c's per-stock-group limit.

# DOA4 pairs five Helena head CATs (helAA..helAE) with one shared helAA.tpr in
# chrthree.afs; each CAT holds that costume's bow override (tag 0x004d001a).
# DOA4 has no hel04 costume; hel06 embeds its own head and carries the override
# inside hel06.cat.
HELENA_HEAD_CAT = {
    "hel00": "helaa",
    "hel01": "helab",
    "hel02": "helac",
    "hel03": "helad",
    "hel05": "helae",
}
EXTRA_HEAD_CATS = frozenset(HELENA_HEAD_CAT.values()) - {"helaa"}

# DOA4's other hairstyles, as h1..h3 of each costume. The game confirms them with
# X, Y and White (0x1235e0); this order gives each button DOA2U's style for it.
# Lei Fang's leiCA has glasses on, and leiDA..leiGA repeat her two styles with the
# beret lei02 and lei05 already wear.
HAIR_HEADS = {
    "kas": ("kasca", "kasda", "kasba"),  # high ponytail, low ponytail, braid; kasaa is hair down
    "lei": ("leiba",),  # braids; leiaa is hair down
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

# DOA4 remakes and recolors of stock DOA2U outfits attached to the stock Cos.
# row as s<stock_group>_<col> (cycled via Left/Right alongside the untouched
# DOA2U stock costume). Column indices leave room for DOA3 Booster Pack stock
# variants (doa3-ayaa0/1 on Ayane group 3 cols 0..1, doa3-gena0 on Gen Fu
# group 0 col 0).
STOCK_VARIANT_OF = {
    "aya00": (0, 0),   # purple ninja -> Ayane stock group 0 (stock aya02)
    "aya04": (3, 2),   # blue vest + plaid skirt -> Ayane stock group 3 (cols 0..1: doa3-ayaa0/1)
    "aya05": (19, 0),  # black/cyan bodysuit -> Ayane stock group 19 (stock aya18)
    "bas02": (0, 0),   # classic cowboy -> Bass stock group 0 (stock bas00)
    "bay01": (0, 0),   # orange flak vest + urban camo -> Bayman stock group 0 (stock bay00)
    "bay02": (5, 0),   # dark grey scuba wetsuit -> Bayman stock group 5 (stock bay05)
    "ein00": (2, 0),   # shirtless + red pants -> Ein stock group 2 (stock ein02)
    "ein01": (3, 0),   # white karate gi -> Ein stock group 3 (stock ein03)
    "ein02": (4, 0),   # white tank + cream pants -> Ein stock group 4 (stock ein04)
    "gen00": (0, 1),   # classic tiger-stripe robe -> Gen Fu stock group 0 (col 0: doa3-gena0)
    "gen01": (2, 0),   # navy/red robe -> Gen Fu stock group 2 (stock gen02)
    "gen03": (5, 0),   # white kung fu -> Gen Fu stock group 5 (stock gen05)
    "hel00": (5, 0),   # black/white lace-up catsuit -> Helena stock group 5 (stock hel05)
    "hel02": (2, 0),   # navy ornate-scroll matador bodice -> Helena stock group 2 (stock hel02)
    "kas00": (0, 0),   # blue kunoichi -> Kasumi stock group 0 (stock kas00)
    "kas01": (5, 0),   # white sailor -> Kasumi stock group 5 (stock kas05, merges into group 4)
    "kas03": (4, 0),   # navy sailor -> Kasumi stock group 4 (stock kas04)
    "kas04": (11, 0),  # crimson gold-chrysanthemum halter + pants -> Kasumi stock group 11 (stock kas16)
    "kas05": (1, 0),   # white/pink cherry-blossom kunoichi -> Kasumi stock group 1 (stock kas01, merges into group 0)
    "kas06": (0, 1),   # black/gold kunoichi -> Kasumi stock group 0 (Cos. 1)
    "kor03": (0, 0),   # denim jacket + yellow eagle tee + jeans -> Hitomi stock group 0 (stock kor00)
    "lei06": (0, 0),   # red classic phoenix qipao -> Lei Fang stock group 0 (stock lei00)
    "lei10": (6, 0),   # blue classic phoenix qipao -> Lei Fang stock group 6 (stock lei17, merges into group 0)
    "lei11": (1, 0),   # white classic phoenix qipao -> Lei Fang stock group 1 (stock lei01, merges into group 0)
    "lei12": (10, 0),  # black classic phoenix qipao -> Lei Fang stock group 10 (stock lei18, merges into group 0)
    "leo00": (5, 0),   # dark tactical -> Leon stock group 5 (stock leo05)
    "leo02": (0, 0),   # desert camo shirt -> Leon stock group 0 (stock leo00)
    "ryu00": (0, 0),   # black leather falcon suit -> Ryu stock group 0 (stock ryu06)
    "ryu01": (1, 0),   # unmasked classic black sleeveless ninja gi -> Ryu stock group 1 (stock ryu00)
    "ryu02": (8, 0),   # red/black fiend -> Ryu stock group 8 (stock ryu08, merges into group 0)
    "ryu03": (3, 0),   # blue sleeveless -> Ryu stock group 3 (stock ryu02)
    "tin01": (2, 0),   # black skull/filigree wrestling bikini -> Tina stock group 2 (stock tin02)
    "tng00": (0, 0),   # traditional Tengu -> Tengu stock group 0 (stock tng00)
    "tng02": (0, 1),   # grey-skin/grey-vest Tengu -> Tengu stock group 0 (Cos. 1)
    "zac02": (2, 0),   # blue atom alien suit -> Zack stock group 2 (stock zac02)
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
    preserve_stock_slots=None,
    existing_active_keys=None,
    include_christie=False,
):
    """Assign (name, host, relative_stem) for all playable DOA2U-fighter DOA4 costumes."""
    playable = []
    for raw in sorted(set(n.lower() for n in names)):
        host = host_of_doa4(raw, include_christie=include_christie)
        if host is None:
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
    preserve_stock = {k.lower(): v for k, v in (preserve_stock_slots or {}).items()}
    active_keys = set(existing_active_keys or ())
    # A hairstyle in another pack would attach to our variant even if its base is missing.
    stock_keys = {(c, stem.partition("h")[0]) for c, stem in active_keys if stem.startswith("s")}
    other_primaries = set(mod_slots.values())
    # Keep preferred columns free only for variants without a usable installed column.
    selected = {name for name, _ in playable}
    reserved = set()
    preserved_stock = {}
    for name, (stock_group, col) in sorted(STOCK_VARIANT_OF.items()):
        char_id = FIGHTERS[name[:3]][0]
        kept = preserve_stock.get(name)
        if kept and kept[:2] == (char_id, stock_group) and 0 <= kept[2] < MAX_STOCK_EXTRAS:
            key = (char_id, f"s{stock_group:02d}_{kept[2]}")
            if name not in selected or key not in stock_keys:
                stock_keys.add(key)
                preserved_stock[name] = kept[2]
                continue
        reserved.add((char_id, f"s{stock_group:02d}_{col}"))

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
        if name not in VARIANT_OF and name not in STOCK_VARIANT_OF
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
        if name in STOCK_VARIANT_OF:
            stock_group, col = STOCK_VARIANT_OF[name]
            if name in preserved_stock:
                target_stem = f"s{stock_group:02d}_{preserved_stock[name]}"
            else:
                # Lower columns are reserved for DOA3 Booster Pack or earlier DOA4 variants.
                for candidate in range(col, MAX_STOCK_EXTRAS):
                    target_stem = f"s{stock_group:02d}_{candidate}"
                    key = (char_id, target_stem)
                    if key not in stock_keys and (candidate == col or key not in reserved):
                        stock_keys.add(key)
                        break
                else:
                    raise ValueError(f"{name}: no free variant column on {host} stock group {stock_group}")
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


def _is_head(stem):
    return HEAD_STEM.fullmatch(stem) is not None or stem in HAIR_HEADS.get(stem[:3], ())


def _needed_heads(bodies):
    """The separate heads these costume bodies can wear."""
    prefixes = {stem[:3] for stem, (_tpr, cat) in bodies.items() if _body_needs_head(cat)}
    return {head for p in prefixes for head in (f"{p}aa", *HAIR_HEADS.get(p, ()))}


def plan_doa4_hair(planned, bodies, heads, other_keys, ours):
    """[(costume, style 1..3, head)]: DOA4's other hairstyles for the planned costumes.

    other_keys: (character ID, stem) of any file this import does not own; a costume keeps the styles a player gave it.
    ours: costume -> what it has installed, which stays: another mod may replace only one file of it.
    """
    hair = []
    for name, host, rel_stem in planned:
        if _body_needs_head(bodies[name][1]):
            char_id = ALL_FIGHTERS[host][0]
            # The game stops at the first style that is missing.
            hair += [(name, style, head) for style, head in takewhile(
                lambda s: s[1] in heads and (f"{rel_stem.as_posix()}h{s[0]}" in ours.get(name, ())
                                             or (char_id, f"{rel_stem.name}h{s[0]}") not in other_keys),
                enumerate(HAIR_HEADS.get(name[:3], ()), 1))]
    return hair


def _is_loose_folder(path):
    """True for a plain folder of .tpr/.cat files (e.g. manually extracted costumes)."""
    path = Path(path)
    return path.is_dir() and any(path.glob("*.tpr")) and not (path / "chrone.afs").is_file()


def collect_doa4_sources(source_path, *, include_christie=False, only=None):
    """Load playable DOA4 costume bodies and needed heads as {stem: (tpr_bytes, cat_bytes)}.

    When `only` is provided, only the requested body stems are read. Separate
    `<prefix>aa` heads (plus Helena's variant head CATs `helab..helae` paired
    with `helaa.tpr`) are read only when at least one selected body omits bone 1.
    """
    wanted = {n.lower() for n in only} if only is not None else None
    path = Path(source_path)
    if _is_loose_folder(path):
        bodies, heads, head_paths, head_cat_paths = {}, {}, {}, {}
        for tpr in sorted(path.glob("*.tpr"), key=lambda p: p.stem.lower()):
            cat = tpr.with_suffix(".cat")
            if not cat.is_file():
                continue
            stem = tpr.stem.lower()
            if COSTUME_STEM.fullmatch(stem) and host_of_doa4(stem, include_christie=include_christie) is not None:
                if wanted is None or stem in wanted:
                    bodies[stem] = (tpr.read_bytes(), cat.read_bytes())
            elif _is_head(stem) and host_of_doa4(stem, include_christie=include_christie) is not None:
                head_paths[stem] = (tpr, cat)
        for cat in sorted(path.glob("*.cat"), key=lambda p: p.stem.lower()):
            stem = cat.stem.lower()
            if stem in EXTRA_HEAD_CATS:
                head_cat_paths[stem] = cat
        for stem in sorted(_needed_heads(bodies)):
            pair = head_paths.get(stem)
            if pair is None:
                continue
            try:
                heads[stem] = (pair[0].read_bytes(), pair[1].read_bytes())
            except OSError:
                pass
        if "helaa" in heads:
            base_tpr = heads["helaa"][0]
            for stem in sorted(EXTRA_HEAD_CATS):
                cat_path = head_cat_paths.get(stem)
                if cat_path is None:
                    continue
                try:
                    heads[stem] = (base_tpr, cat_path.read_bytes())
                except OSError:
                    pass
        return bodies, heads

    source = open_source(str(source_path))
    try:
        if detect(source) != "doa4":
            raise ValueError("Choose a Dead or Alive 4 ISO, extracted disc folder, or .tpr/.cat folder")
        bodies, heads, head_entries, head_cat_entries = {}, {}, {}, {}
        for arc in DOA4_ARCHIVES:
            with AfsReader.open_disc(source, arc) as afs:
                for stem, tpr_i, cat_i in afs.iter_pairs("tpr", "cat"):
                    if host_of_doa4(stem, include_christie=include_christie) is None:
                        continue
                    if COSTUME_STEM.fullmatch(stem):
                        if wanted is None or stem in wanted:
                            bodies[stem] = (afs.read(tpr_i), afs.read(cat_i))
                    elif _is_head(stem):
                        head_entries[stem] = (arc, tpr_i, cat_i)
                for idx, raw_name in enumerate(afs.names):
                    if not raw_name:
                        continue
                    low = raw_name.lower()
                    if low.endswith(".cat") and low[:-4] in EXTRA_HEAD_CATS:
                        head_cat_entries[low[:-4]] = (arc, idx)
        by_arc = {}
        for stem in sorted(_needed_heads(bodies)):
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
        if "helaa" in heads:
            base_tpr = heads["helaa"][0]
            cat_by_arc = {}
            for stem in sorted(EXTRA_HEAD_CATS):
                entry = head_cat_entries.get(stem)
                if entry is not None:
                    cat_by_arc.setdefault(entry[0], []).append((stem, entry[1]))
            for arc, items in cat_by_arc.items():
                with AfsReader.open_disc(source, arc) as afs:
                    for stem, cat_i in items:
                        try:
                            heads[stem] = (base_tpr, afs.read(cat_i))
                        except (OSError, ValueError):
                            pass
        return bodies, heads
    finally:
        source.close()


def _primary_installed(out_dir, parent_name, parent_rel_stem):
    dst = safe_mod_dir(out_dir, parent_name) / parent_rel_stem
    return dst.with_suffix(".xpr").is_file() and dst.with_suffix(".cat").is_file()


# Prefixed with "._" so mod_loader.c skips it (never hashed into online digests).
MANIFEST_REL = Path("costumes", DOA4_MANIFEST)


def _manifest_bytes(stems_map):
    return (json.dumps({"stems": dict(sorted(stems_map.items()))}, indent=2) + "\n").encode("utf-8")


def _imported_stems(mod_dir):
    """What an earlier import wrote in a costume's mod folder, as costumes/<fighter>/<stem>."""
    costumes = mod_dir / "costumes"
    if not costumes.is_dir():  # on Linux the game also finds one renamed to Costumes
        costumes = next((d for d in mod_dir.glob("*") if d.name.lower() == "costumes"), costumes)
    listed = doa4_listed_stems(costumes)
    if listed is not None:
        return listed
    # No release imported without a manifest; builds before the first one did, as rNN.
    return {f"costumes/{p.parent.name}/{p.stem}".lower() for p in costumes.glob("*/*")
            if re.fullmatch(r"r[0-9]{2}", p.stem.lower())}


def _costume_files(mod_dir):
    """(files an earlier import wrote, the player's own) in a costume's mod folder, relative to it."""
    files = [p.relative_to(mod_dir) for p in sorted((mod_dir / "costumes").rglob("*"))
             if p.is_file() and p.suffix.lower() in (".xpr", ".cat", ".mcl")]
    imported = _imported_stems(mod_dir)
    ours = [rel for rel in files if rel.with_suffix("").as_posix().lower() in imported]
    return ours, [rel for rel in files if rel not in ours]


def _publish_mod_dir(out_dir, name, rel_stem, xpr, cat, mcl, hair=()):
    """Stage and swap one DOA4 costume mod's files into `out_dir/name`; hair is its (xpr, cat, mcl) h1, h2, ...

    Returns how many of those it installed: they stop at a player's own.
    """
    mod_dir = safe_mod_dir(out_dir, name)
    installed, own = _costume_files(mod_dir)
    own_stems = {rel.with_suffix("").as_posix().lower() for rel in own}
    new_files, stems = {}, {}
    for style, files in enumerate(((xpr, cat, mcl), *hair)):
        suffix = f"h{style}" if style else ""
        stem = rel_stem.with_name(rel_stem.name + suffix)
        if stem.as_posix().lower() in own_stems:
            if style:
                break
            raise FileExistsError(f"{mod_dir / stem} is not from this import; move it to a mod folder of its own")
        stems[name.lower() + suffix] = stem.as_posix()
        for ext, data in zip((".xpr", ".cat", ".mcl"), files):
            if data or ext != ".mcl":
                new_files[stem.with_suffix(ext)] = data
    new_files[MANIFEST_REL] = _manifest_bytes(stems)
    new_rel_set = {p.as_posix().lower() for p in new_files}
    remove = [rel for rel in installed if rel.as_posix().lower() not in new_rel_set]
    publish_mod_files(out_dir, name, new_files, remove_paths=remove)
    return len(stems) - 1


def _convert_worker(task):
    (
        name,
        body_tpr,
        body_cat,
        head_pair,
        host,
        template_cat,
        stock_offsets,
        christie_skeleton,
        effect_pack,
        joint_template,
        head_bow_override,
        shadow_prisms,
    ) = task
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
            effect_pack=effect_pack,
            shadow_prisms=shadow_prisms,
            joint_template=joint_template,
            head_bow_override=head_bow_override,
        )
        return name, xpr, cat, mcl, notes, None
    except Exception:
        return name, None, None, None, None, traceback.format_exc()


def _christie_skeleton_path(disc_dir, christie_dir=None):
    base = Path(christie_dir) if christie_dir is not None else Path(disc_dir).parent / "christie"
    return base / "cos00.cat"


def _remove_stale_costumes(out_dir, name):
    mod_dir = safe_mod_dir(out_dir, name)
    stale, own = _costume_files(mod_dir)
    keep = {MANIFEST_REL: _manifest_bytes({})} if own else {}  # still says that none of theirs is an import's
    if not own and (mod_dir / MANIFEST_REL).is_file():
        stale.append(MANIFEST_REL)
    if stale or own and doa4_listed_stems(mod_dir / "costumes"):
        publish_mod_files(out_dir, name, keep, remove_paths=stale)


def import_doa4(source_path, disc_dir, out_dir, *, only=None, jobs=4, christie_dir=None):
    """Convert DOA4 costumes from `source_path` into `out_dir` mods."""
    require_numpy()
    out_dir = Path(out_dir)
    christie_cat = _christie_skeleton_path(disc_dir, christie_dir)
    want_christie = only is None or any(n.lower().startswith("cri") for n in only)
    christie_cat_bytes = christie_cat.read_bytes() if want_christie and christie_cat.is_file() else None
    christie_skeleton = tag8_skeleton(christie_cat_bytes) if christie_cat_bytes is not None else None
    include_christie = christie_skeleton is not None

    all_primary = find_mod_primary_slots(out_dir)
    all_stock = find_mod_stock_slots(out_dir)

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
    else:
        selected = all_names

    # What this import replaces; a player's own files in those folders count as anyone's.
    ours = {name: _imported_stems(out_dir / name) for name in selected}
    existing_next = next_slots_in(out_dir, ignore_rel_by_mod=ours)
    existing_occ = occupied_slots_in(out_dir, ignore_rel_by_mod=ours)
    # Its hairstyles count only where another mod replaces one file: the game then loads them with the costumes.
    existing_pairs = extra_pair_counts_in(out_dir, ignore_rel_by_mod={
        name: {stem for stem in stems if stem[-2:-1] != "h"} for name, stems in ours.items()})
    # A player's own hairstyle beside a costume is no reason to move the costume off its column.
    beside = {name: {*stems, *(f"{stem}h{style}" for stem in stems for style in (1, 2, 3))}
              for name, stems in ours.items()}
    existing_keys = active_costume_keys_in(out_dir, ignore_rel_by_mod=beside)
    # Nor is another mod's version of one this import installed.
    our_hair = {stem for stems in ours.values() for stem in stems if stem[-2:-1] == "h"}
    existing_keys = {(c, stem) for c, stem in existing_keys if f"costumes/{c:02d}/{stem}" not in our_hair}
    installed_primaries = {k: v for k, v in all_primary.items() if k not in selected}
    preserve_primaries = {name: (char_id, slot) for name, (char_id, slot) in all_primary.items()
                          if f"costumes/{char_id:02d}/{slot:02d}" in ours.get(name, ())}

    planned = plan_doa4_layout(
        selected,
        existing_next_slots=existing_next,
        existing_occupied_slots=existing_occ,
        existing_pair_counts=existing_pairs,
        existing_mod_slots=installed_primaries,
        preserve_primary_slots=preserve_primaries,
        preserve_stock_slots=all_stock,
        existing_active_keys=existing_keys,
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
    shadow_prisms = load_stock_shadow_prisms(disc_dir, templates)
    effect_packs, effect_errors = {}, {}
    for tmpl_host in sorted(stock_hosts):
        try:
            effect_packs.update(load_stock_effect_packs(disc_dir, {tmpl_host: templates[tmpl_host]}))
        except Exception:
            effect_errors[tmpl_host] = traceback.format_exc()
    # Only whole pairs were counted above, so half of one is not kept.
    pairs = active_costume_keys_in(out_dir, suffixes=(".xpr",)) & active_costume_keys_in(out_dir, suffixes=(".cat",))
    whole = {f"costumes/{c:02d}/{stem}" for c, stem in pairs}
    hair = plan_doa4_hair(planned, bodies, heads, active_costume_keys_in(out_dir, ignore_rel_by_mod=ours),
                          {name: stems & whole for name, stems in ours.items()})
    tasks = []
    by_name = {}
    for name, host, _rel_stem in planned:
        tmpl_host = "kor" if host == "cri" else host
        if tmpl_host in effect_errors:
            by_name[name] = (None, None, None, None, effect_errors[tmpl_host])
            continue
        body_tpr, body_cat = bodies[name]
        default_head = f"{name[:3]}aa"
        head_stem = HELENA_HEAD_CAT.get(name, default_head)
        head_pair = heads.get(head_stem)
        head_bow_override = True
        if head_pair is None:
            head_pair = heads.get(default_head)
            head_bow_override = head_stem == default_head
        tasks.append((
            name,
            body_tpr,
            body_cat,
            head_pair,
            host,
            templates[tmpl_host],
            None if host == "cri" else stock_offsets[host],
            christie_skeleton if host == "cri" else None,
            effect_packs.get(tmpl_host),
            christie_cat_bytes if host == "cri" else None,
            head_bow_override,
            shadow_prisms.get(tmpl_host),
        ))
    base_tasks = {task[0]: task for task in tasks}
    for name, style, head_stem in hair:
        if name in base_tasks:
            task = base_tasks[name]
            tasks.append((f"{name}h{style}", *task[1:3], heads[head_stem], *task[4:]))

    by_name.update((r[0], r[1:]) for r in run_parallel(_convert_worker, tasks, jobs))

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
        styles = []
        for style in range(1, 1 + sum(planned_name == name for planned_name, _style, _head in hair)):
            *files, _notes, error = by_name[f"{name}h{style}"]
            if error is not None:
                # The costume still works without it, so this does not fail the import.
                print(f"{name}h{style}: hairstyle skipped\n{error}", file=sys.stderr)
                break
            styles.append(files)
        try:
            hairstyles = _publish_mod_dir(out_dir, name, rel_stem, xpr, cat, mcl, styles)
        except OSError as error:
            failed += 1
            failed_names.add(name)
            print(f"{name}: ERROR: {error}", file=sys.stderr)
            continue
        written += 1
        mcl_note = f", {len(mcl)} mcl" if mcl else ""
        if hairstyles:
            mcl_note += f", {hairstyles} more hairstyle(s)"
        extra_note = f" [{'; '.join(notes)}]" if notes else ""
        print(f"{name}: {host} -> {rel_stem.as_posix()} ({len(xpr)} xpr, {len(cat)} cat{mcl_note}){extra_note}")
    if not only and failed == 0:
        for name in all_names - planned_names:
            _remove_stale_costumes(out_dir, name)
        # A loose folder can hold fewer costumes than are installed; the rest keep their old layout.
        # A disc always carries the full set, so costumes it lacks must not block its receipt.
        installed = set()
        if _is_loose_folder(source_path):
            installed = {p.parents[2].name.lower() for p in out_dir.glob("*/costumes/*/*.xpr")}
        untouched = sorted(
            n for n in installed - all_names
            if COSTUME_STEM.fullmatch(n) and host_of_doa4(n, include_christie=include_christie) is not None
        )
        if untouched:
            print(f"Not refreshed, because the source does not include them: {', '.join(untouched)}")
        else:
            out_dir.mkdir(parents=True, exist_ok=True)
            (out_dir / RECEIPT_NAME).write_text(
                json.dumps({"christie": include_christie, "layout": RECEIPT_LAYOUT}) + "\n",
                encoding="utf-8",
                newline="\n",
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
    parser.add_argument("--jobs", type=int, default=min(12, os.cpu_count() or 1), help="parallel worker count")
    args = parser.parse_args(argv)
    if Path(args.out).resolve() == (ROOT / "mods").resolve() and refuse_if_running(ROOT):
        return RUNNING_EXIT

    try:
        return import_doa4(
            args.source,
            args.disc,
            args.out,
            only=args.only,
            jobs=args.jobs,
            christie_dir=args.christie_dir,
        )
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA4 costume import failed: {error}", file=sys.stderr)
        return PACKAGES_EXIT if isinstance(error, ImportError) else 1


if __name__ == "__main__":
    sys.exit(main())
