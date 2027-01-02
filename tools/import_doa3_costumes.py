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
from contextlib import contextmanager
import errno
import json
import os
from pathlib import Path
import re
import sys
import traceback

from costume_doa3 import convert_doa3_pair
from costume_doa3_physics import add_land_gravity
from costume_doa4_rig import load_stock_host_data
from disc_source import resolve_disc_file
from costume_format import (
    AfsReader,
    FIGHTERS,
    MAX_EXTRA_SLOTS,
    active_costume_keys_in,
    active_costume_pairs_in,
    allocate_primary_slot,
    decrypt_doa2u,
    extra_pair_counts_in,
    find_mod_primary_slots,
    host_of_doa3,
    is_canonical_primary_stem,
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
BOOSTER_PATTERN = re.compile(r"^[a-z]{3}a[012]$")
# Prefixed with "._" so mod_loader.c skips it (never hashed into online digests).
MANIFEST_REL = Path("costumes", "._doa3_manifest.json")
DOA3_DISC_RECEIPT = ".doa3-costumes.json"
DOA3_DISC_LAYOUT = 7
MAX_STOCK_EXTRAS = 8  # Matches extra_costumes.c's per-stock-group limit.

# DOA3 Booster Pack costumes already present in stock DOA2U.
BOOSTER_STOCK_DUPES = frozenset({
    "doa3-kasa0",  # Kasumi white winter sailor, DOA3 C4 ponytail (stock kas05)
    "doa3-kasa1",  # Kasumi navy winter sailor, DOA3 C5 braid (stock kas04)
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

# Stock-row placement for Booster Pack duplicates when opted in via --include-duplicates.
BOOSTER_DUPE_STOCK_VARIANTS = {
    "doa3-kasa0": (5, 1),  # DOA3 C4 white winter sailor (ponytail) -> Kasumi stock group 5
    "doa3-kasa1": (4, 1),  # DOA3 C5 navy winter sailor (braid) -> Kasumi stock group 4
}

# Curated DOA3 disc (loadfile.afs) costumes absent from stock DOA2U, the
# DOA3 Booster Pack, and DOA4. Present on USA 3.0, Japan 3.1, and Europe 3.2,
# except hik03 and nin03, which USA 3.0 omits. bas03 (bas02 in blue) is absent
# too, but its converted CAT is over CAT_LIMIT.
DISC_DEFAULT_STEMS = frozenset({
    "kas08", "kas07", "kas06",  # Kasumi C3 (argyle vest + plaid skirt: ponytail, hair down, braid)
    "tin01", "tin02",           # Tina C1 (blue/zebra) + C1 alt (green/leopard)
    "aya02",                    # Ayane C1 (black sweater/vest/armor)
    "aya00", "aya01",           # Ayane C2 (purple & white butterfly dresses, DOA3 styling)
    "kte00",                    # Ein C1 (black trench coat + sunglasses)
    "nin00", "nin01", "nin02", "nin03",  # Hayate's, on Ein: green, white, red, bare arms
    "jan00", "jan02",           # Jann Lee: white / black trousers with a dragon
    "jan01", "jan03",           # Jann Lee: purple / yellow sleeveless suit
    "ryu00",                    # Hayabusa: black, face uncovered
    "ryu01", "ryu02",           # Hayabusa: brown / white, hooded
    "bas00", "bas01", "bas02",  # Bass: black vest, cow-print vest, red shirt
    "bay01", "bay02", "bay03",  # Leon: open camouflage, black and red, bare chest
    "sam01",                    # Bayman: dark uniform and cap
    "gen01",                    # Gen Fu: straw hat
    "zac01",                    # Zack: purple shirt, white trousers
    "hik03",                    # Helena: purple belly dancer
    "kor07",                    # Hitomi: pink bikini and snorkel
})

# Optional DOA3 disc stock-duplicate / subtle-variant costumes (imported only
# with --include-duplicates or explicit --only). C4/C5 (kas11..kas16) exist on
# DOA3 Japan 3.1 / Europe 3.2 only; USA 3.0 omits them from loadfile.afs.
DISC_DUPLICATE_STEMS = frozenset({
    "kas03", "kas02", "kas00",  # Kasumi C1 (blue cranes, DOA3 shade/kanji: ponytail, hair down, braid)
    "kas05", "kas04", "kas01",  # Kasumi C2 (white cherry blossoms, DOA3 shade/kanji: ponytail, hair down, braid)
    "kas12", "kas13", "kas11",  # Kasumi C4 (white winter sailor, JP/EUR only: ponytail, hair down, braid)
    "kas15", "kas16", "kas14",  # Kasumi C5 (navy winter sailor, JP/EUR only: ponytail, hair down, braid)
})

# DOA3 disc Left/Right color variants grouped onto one standalone Cos. row.
DISC_VARIANT_OF = {
    "tin02": ("tin01", 1),  # green crop top / leopard pants -> Tina C1 tin01
    "jan02": ("jan00", 1),  # black trousers -> Jann Lee jan00
    "jan03": ("jan01", 1),  # yellow -> Jann Lee jan01
    "ryu02": ("ryu01", 1),  # white -> Hayabusa ryu01
}

# DOA3 disc held-button hairstyles (base_stem, hair_index 1..3).
# Matches DOA3 default.xbe column order and DOA2U select_costume_column_from_pad:
# default = ponytail (h0), Y = hair down (h1), X = braid (h2).
DISC_HAIR_OF = {
    "kas07": ("kas08", 1),  # Kasumi C3 hair down
    "kas06": ("kas08", 2),  # Kasumi C3 braid
    "kas02": ("kas03", 1),  # Kasumi C1 hair down
    "kas00": ("kas03", 2),  # Kasumi C1 braid
    "kas04": ("kas05", 1),  # Kasumi C2 hair down
    "kas01": ("kas05", 2),  # Kasumi C2 braid
    "kas13": ("kas12", 1),  # Kasumi C4 hair down (JP/EUR)
    "kas11": ("kas12", 2),  # Kasumi C4 braid (JP/EUR)
    "kas16": ("kas15", 1),  # Kasumi C5 hair down (JP/EUR)
    "kas14": ("kas15", 2),  # Kasumi C5 braid (JP/EUR)
}

# DOA3 disc variants attached to existing DOA2U stock Cos. rows as s<gg>_<col>[h<h>].
# Preferred columns stay disjoint from BOOSTER_STOCK_VARIANTS and DOA4 STOCK_VARIANT_OF;
# free-column fallback avoids collisions with other active costume packs.
DISC_STOCK_VARIANTS = {
    "aya00": (1, 0),  # purple butterfly dress (red hem) -> Ayane stock group 1
    "aya01": (1, 1),  # white butterfly dress (purple hem, pink bandana) -> Ayane stock group 1
    "kas03": (0, 2),  # DOA3 C1 blue kunoichi -> Kasumi stock group 0 (cols 0..1: DOA4 kas00/kas06)
    "kas05": (1, 1),  # DOA3 C2 white kunoichi -> Kasumi stock group 1 (col 0: DOA4 kas05)
    "kas12": (5, 1),  # DOA3 C4 white winter sailor -> Kasumi stock group 5 (col 0: DOA4 kas01)
    "kas15": (4, 1),  # DOA3 C5 navy winter sailor -> Kasumi stock group 4 (col 0: DOA4 kas03)
}


def _load_manifest(mod_dir):
    """Return {stem_lower: rel_stem_posix} owned by this importer in `mod_dir`."""
    path = Path(mod_dir) / MANIFEST_REL
    if not path.is_file():
        return {}
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}
    stems = data.get("stems") if isinstance(data, dict) else None
    if not isinstance(stems, dict):
        return {}
    out = {}
    for k, v in stems.items():
        if isinstance(k, str) and isinstance(v, str):
            p = Path(v)
            if not p.is_absolute() and ".." not in p.parts:
                out[k.lower()] = p.as_posix()
    return out


def _manifest_bytes(stems_map):
    return (json.dumps({"stems": dict(sorted(stems_map.items()))}, indent=2) + "\n").encode("utf-8")


@contextmanager
def _mod_write_lock(out_dir, name):
    """Serialize read-to-publish mod updates across concurrent importer processes."""
    out_dir = Path(out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    lock_path = out_dir / f".{name}.lock"
    with open(lock_path, "a+b") as handle:
        fd = handle.fileno()
        if sys.platform == "win32":
            import msvcrt
            os.lseek(fd, 0, os.SEEK_SET)
            while True:
                try:
                    msvcrt.locking(fd, msvcrt.LK_LOCK, 1)
                    break
                except OSError as error:
                    if error.errno not in (errno.EDEADLOCK, errno.EACCES):
                        raise
            try:
                yield
            finally:
                os.lseek(fd, 0, os.SEEK_SET)
                msvcrt.locking(fd, msvcrt.LK_UNLCK, 1)
        else:
            import fcntl
            fcntl.flock(fd, fcntl.LOCK_EX)
            try:
                yield
            finally:
                fcntl.flock(fd, fcntl.LOCK_UN)


def _receipt_matches_current_layout(path):
    if path.is_symlink() or not path.is_file():
        return False
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    return (
        isinstance(data, dict)
        and isinstance(data.get("layout"), int)
        and not isinstance(data.get("layout"), bool)
        and data["layout"] == DOA3_DISC_LAYOUT
    )


def _pair_files(rel_stem):
    p = Path(rel_stem)
    return (p.with_suffix(".xpr"), p.with_suffix(".cat"))


def _manifest_primary_slot(mod_dir, raw_stem, expected_char_id):
    """Return validated (char_id, slot) for a manifest-owned primary pair, or None."""
    rel = _load_manifest(mod_dir).get(raw_stem.lower())
    if not rel:
        return None
    p = Path(rel)
    stem = p.stem.lower()
    if stem.startswith(("s", "r")) or "_" in stem or "h" in stem:
        return None
    try:
        char_id = int(p.parent.name)
        slot = int(stem)
    except ValueError:
        return None
    if char_id != expected_char_id or not (0 <= slot < MAX_EXTRA_SLOTS):
        return None
    dst = Path(mod_dir) / p
    if not (dst.with_suffix(".xpr").is_file() and dst.with_suffix(".cat").is_file()):
        return None
    return (char_id, slot)


def _primary_installed(out_dir, mod_name, rel_stem):
    dst = safe_mod_dir(out_dir, mod_name) / rel_stem
    return dst.with_suffix(".xpr").is_file() and dst.with_suffix(".cat").is_file()


def _reject_path_overlap(src_dir, dst_dir):
    src = Path(src_dir).resolve()
    dst = Path(dst_dir).resolve()
    if src == dst or src in dst.parents or dst in src.parents:
        raise ValueError(f"source folder {src} overlaps output mod folder {dst}")


def _remove_owned_mod_files(out_dir, mod_name):
    """Remove only importer-owned costume files from `out_dir/mod_name`, preserving other files."""
    mod_dir = safe_mod_dir(out_dir, mod_name)
    if not mod_dir.is_dir():
        return
    owned = _load_manifest(mod_dir)
    if not owned:
        return
    remove = [MANIFEST_REL]
    for rel in owned.values():
        remove.extend(_pair_files(rel))
    publish_mod_files(out_dir, mod_name, {}, remove_paths=remove)


def plan_booster_layout(
    stems,
    existing_next_slots=None,
    existing_mod_slots=None,
    include_duplicates=False,
    *,
    existing_occupied_slots=None,
    existing_pair_counts=None,
    preserve_primary_slots=None,
    existing_active_keys=None,
):
    """Assign (mod_name, host, relative_stem, source_stem) for DOA3 Booster Pack costumes.

    `stems` is an iterable of lowercase DOA3 Booster stems (e.g. 'ayaa0', 'baya1').
    When DOA4's `leo03` is present in `existing_mod_slots`, `doa3-baya0` is skipped
    as a duplicate and `doa3-baya1` attaches as `leo03`'s Left/Right variant.
    Otherwise `doa3-baya0` takes a primary row and `doa3-baya1` attaches to it.
    """
    next_slot = dict(existing_next_slots or {})
    if existing_occupied_slots is not None:
        occupied = {c: set(slots) for c, slots in existing_occupied_slots.items()}
    else:
        occupied = {c: set(range(min(n, MAX_EXTRA_SLOTS))) for c, n in next_slot.items()}
    if existing_pair_counts is not None:
        pair_counts = dict(existing_pair_counts)
    else:
        pair_counts = {c: len(slots) for c, slots in occupied.items()}
    mod_slots = {k.lower(): v for k, v in (existing_mod_slots or {}).items()}
    preserve = {k.lower(): v for k, v in (preserve_primary_slots or {}).items()}
    leo_id = FIGHTERS["leo"][0]
    has_doa4_leo03 = "leo03" in mod_slots and mod_slots["leo03"][0] == leo_id

    def reserve_pair(host, char_id):
        used = pair_counts.get(char_id, 0)
        if used >= MAX_EXTRA_SLOTS:
            raise ValueError(
                f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra costume pairs"
            )
        pair_counts[char_id] = used + 1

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
    elif any(m == "doa3-baya0" for m, _, _ in items) or (
        "doa3-baya0" in mod_slots and mod_slots["doa3-baya0"][0] == leo_id
    ):
        variant_of["doa3-baya1"] = ("doa3-baya0", 1)

    other_primaries = set(mod_slots.values())
    active_keys = set(existing_active_keys or ())
    stock_keys = {(c, stem.partition("h")[0]) for c, stem in active_keys if stem.startswith("s")}
    dupe_stock_variants = BOOSTER_DUPE_STOCK_VARIANTS if include_duplicates else {}
    base_slots = dict(mod_slots)
    primaries = [
        (mod_name, host, raw) for mod_name, host, raw in items
        if mod_name not in BOOSTER_STOCK_VARIANTS
        and mod_name not in dupe_stock_variants
        and mod_name not in variant_of
    ]
    # Reserve valid preserved primary rows first so new primaries never steal them.
    assigned_slots = {}
    for mod_name, host, _raw in primaries:
        char_id, _ = FIGHTERS[host]
        kept = preserve.get(mod_name)
        if kept is not None and kept[0] == char_id and 0 <= kept[1] < MAX_EXTRA_SLOTS:
            contested = (
                kept in other_primaries
                or (char_id, f"{kept[1]:02d}") in active_keys
            )
            if contested:
                # Do not silently relocate a primary that has an installed dependent variant.
                has_dep = any(
                    (char_id, f"{kept[1]:02d}_{col}") in active_keys
                    for col in range(1, 8)
                )
                if has_dep:
                    raise ValueError(
                        f"{mod_name}: preserved slot costumes/{char_id:02d}/{kept[1]:02d} "
                        f"conflicts with another active mod while a dependent variant is installed"
                    )
            elif kept[1] not in assigned_slots.get(char_id, ()):
                occupied.setdefault(char_id, set()).add(kept[1])
                assigned_slots.setdefault(char_id, set()).add(kept[1])
                base_slots[mod_name] = kept

    planned = []
    # Primary rows first so variants can resolve their parent's slot.
    for mod_name, host, raw in primaries:
        char_id, _ = FIGHTERS[host]
        reserve_pair(host, char_id)
        if mod_name in base_slots:
            slot = base_slots[mod_name][1]
        else:
            slot = allocate_primary_slot(next_slot, occupied, char_id)
            if slot is None:
                raise ValueError(f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra slots")
            base_slots[mod_name] = (char_id, slot)
        planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", f"{slot:02d}"), raw))

    for mod_name, host, raw in items:
        if mod_name in BOOSTER_STOCK_VARIANTS:
            stock_group, col = BOOSTER_STOCK_VARIANTS[mod_name]
            char_id, _ = FIGHTERS[host]
            target_stem = f"s{stock_group:02d}_{col}"
            if (char_id, target_stem) in active_keys:
                raise ValueError(
                    f"{mod_name}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
                )
            stock_keys.add((char_id, target_stem))
            reserve_pair(host, char_id)
            planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", target_stem), raw))
        elif mod_name in dupe_stock_variants:
            stock_group, col = dupe_stock_variants[mod_name]
            char_id, _ = FIGHTERS[host]
            for candidate in range(col, MAX_STOCK_EXTRAS):
                target_stem = f"s{stock_group:02d}_{candidate}"
                key = (char_id, target_stem)
                if key not in stock_keys:
                    stock_keys.add(key)
                    break
            else:
                raise ValueError(f"{mod_name}: no free variant column on {host} stock group {stock_group}")
            reserve_pair(host, char_id)
            planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", target_stem), raw))
        elif mod_name in variant_of:
            parent, col = variant_of[mod_name]
            char_id, slot = base_slots[parent]
            target_stem = f"{slot:02d}_{col}"
            if (char_id, target_stem) in active_keys:
                raise ValueError(
                    f"{mod_name}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
                )
            reserve_pair(host, char_id)
            planned.append((mod_name, host, Path("costumes", f"{char_id:02d}", target_stem), raw))

    return planned


_STOCK_BASE_RE = re.compile(r"^s([0-9]{2})_([0-7])$")


def _hair_predecessors(stem):
    """Return required (base_stem, lower_hair_stems...) for `stem` in dependency order."""
    stem = stem.lower()
    if stem in DISC_VARIANT_OF:
        return [DISC_VARIANT_OF[stem][0]]
    if stem in DISC_HAIR_OF:
        base, hair_idx = DISC_HAIR_OF[stem]
        lower = [
            s for s, (b, h) in sorted(DISC_HAIR_OF.items(), key=lambda kv: kv[1][1])
            if b == base and h < hair_idx
        ]
        return [base, *lower]
    return []


def _installed_dependency_rel(stem, installed_owned):
    """Return normalized relative stem when an installed dependency is correctly placed, else None."""
    rel = installed_owned.get(stem)
    if rel is None:
        return None
    host = host_of_doa3(stem)
    if host is None:
        return None
    char_id, _ = FIGHTERS[host]
    rel = Path(rel)
    if rel.parent != Path("costumes", f"{char_id:02d}"):
        return None
    stem_str = rel.name.lower()
    if stem in DISC_STOCK_VARIANTS:
        stock_group, _ = DISC_STOCK_VARIANTS[stem]
        m = _STOCK_BASE_RE.fullmatch(stem_str)
        if m is None or int(m.group(1)) != stock_group:
            return None
        return rel.with_name(stem_str)
    if stem in DISC_HAIR_OF:
        base, hair_idx = DISC_HAIR_OF[stem]
        base_rel = _installed_dependency_rel(base, installed_owned)
        if base_rel is None:
            return None
        expected = base_rel.with_name(f"{base_rel.name}h{hair_idx}")
        return expected if rel == expected else None
    if stem not in DISC_VARIANT_OF and is_canonical_primary_stem(stem_str):
        return rel.with_name(stem_str)
    return None


def plan_doa3_disc_layout(
    stems,
    *,
    include_duplicates=False,
    explicit_stems=None,
    existing_next_slots=None,
    existing_occupied_slots=None,
    existing_pair_counts=None,
    existing_active_keys=None,
    preserve_stems=None,
):
    """Assign (stem, host, relative_stem) for curated DOA3 disc (loadfile.afs) costumes.

    By default, plans only the curated DOA3-only costumes and distinct DOA3
    stock-row variants absent from stock DOA2U, the Booster Pack, and DOA4
    (`DISC_DEFAULT_STEMS`). With `include_duplicates=True`, also includes the
    optional stock-duplicate/subtle-variant DOA3 costumes present on the disc
    (`DISC_DUPLICATE_STEMS`, e.g. Kasumi C1/C2 on all versions and C4/C5 on
    Japan 3.1 / Europe 3.2). When `explicit_stems` is given (`--only`), plans
    those stems while preserving grouped variant/hairstyle/stock placement.
    `preserve_stems` maps only stems whose files survive publication to their
    existing relative paths.
    """
    available = {s.lower() for s in stems}
    if explicit_stems is not None:
        raw_selected = {s.lower() for s in explicit_stems} & available
    else:
        wanted = DISC_DEFAULT_STEMS | DISC_DUPLICATE_STEMS if include_duplicates else DISC_DEFAULT_STEMS
        raw_selected = wanted & available

    selected = {}
    for stem in sorted(raw_selected):
        host = host_of_doa3(stem)
        if host is not None:
            selected[stem] = host

    next_slot = dict(existing_next_slots or {})
    if existing_occupied_slots is not None:
        occupied = {c: set(slots) for c, slots in existing_occupied_slots.items()}
    else:
        occupied = {c: set(range(min(n, MAX_EXTRA_SLOTS))) for c, n in next_slot.items()}
    if existing_pair_counts is not None:
        pair_counts = dict(existing_pair_counts)
    else:
        pair_counts = {c: len(slots) for c, slots in occupied.items()}
    active_keys = set(existing_active_keys or ())
    stock_keys = {(c, stem.partition("h")[0]) for c, stem in active_keys if stem.startswith("s")}
    reserved_stock = {
        (FIGHTERS[host_of_doa3(name)][0], f"s{group:02d}_{col}")
        for name, (group, col) in DISC_STOCK_VARIANTS.items()
    }
    preserve = {k.lower(): Path(v) for k, v in (preserve_stems or {}).items()}

    def reserve_pair(host, char_id):
        used = pair_counts.get(char_id, 0)
        if used >= MAX_EXTRA_SLOTS:
            raise ValueError(
                f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra costume pairs"
            )
        pair_counts[char_id] = used + 1

    # Seed already-installed base paths (for partial --only refreshes of child variants/hairs).
    base_rel = {}
    for stem in preserve:
        if stem in selected or stem in DISC_HAIR_OF or stem in DISC_VARIANT_OF:
            continue
        rel = _installed_dependency_rel(stem, preserve)
        if rel is not None:
            base_rel[stem] = rel

    primaries = [
        (stem, host) for stem, host in selected.items()
        if stem not in DISC_STOCK_VARIANTS and stem not in DISC_VARIANT_OF and stem not in DISC_HAIR_OF
    ]
    stock_bases = [
        (stem, host) for stem, host in selected.items()
        if stem in DISC_STOCK_VARIANTS
    ]
    variants = [
        (stem, host) for stem, host in selected.items()
        if stem in DISC_VARIANT_OF
    ]
    hairs = sorted(
        ((stem, host) for stem, host in selected.items() if stem in DISC_HAIR_OF),
        key=lambda item: (DISC_HAIR_OF[item[0]][0], DISC_HAIR_OF[item[0]][1], item[0]),
    )

    # Pre-reserve valid preserved primary slots so new primaries never steal them.
    # Own installed children (00_1, 00h1) legitimately share `slot` in `occupied`,
    # so test exact `(char_id, stem_str) not in active_keys` for own preserved primaries.
    assigned_primaries = {}
    for stem, host in primaries:
        char_id, _ = FIGHTERS[host]
        kept = preserve.get(stem)
        if kept is None or kept.parent.name != f"{char_id:02d}":
            continue
        stem_str = kept.name.lower()
        if not is_canonical_primary_stem(stem_str):
            continue
        slot = int(stem_str)
        if (char_id, stem_str) in active_keys:
            has_dep = any(
                (char_id, f"{stem_str}_{col}") in active_keys for col in range(1, 8)
            ) or any(
                (char_id, f"{stem_str}h{h}") in active_keys for h in range(1, 4)
            )
            if has_dep:
                raise ValueError(
                    f"{stem}: preserved slot costumes/{char_id:02d}/{stem_str} "
                    f"conflicts with another active mod while a dependent variant is installed"
                )
            continue
        if slot not in assigned_primaries.get(char_id, ()):
            occupied.setdefault(char_id, set()).add(slot)
            assigned_primaries.setdefault(char_id, set()).add(slot)
            base_rel[stem] = Path("costumes", f"{char_id:02d}", stem_str)

    # Pre-reserve valid preserved stock-variant columns so sibling variants never steal them.
    # Own installed hairstyles (sGG_Ch1) put (char_id, sGG_C) into `stock_keys`, so
    # verify exact `(char_id, stem_str) not in active_keys` and no foreign hair collision.
    preserved_rels = {rel.as_posix().lower() for rel in preserve.values()}
    for stem, host in stock_bases:
        char_id, _ = FIGHTERS[host]
        stock_group, _col = DISC_STOCK_VARIANTS[stem]
        kept = preserve.get(stem)
        if kept is None or kept.parent.name != f"{char_id:02d}":
            continue
        stem_str = kept.name.lower()
        m = _STOCK_BASE_RE.fullmatch(stem_str)
        if m is None or int(m.group(1)) != stock_group:
            continue
        foreign_hair = any(
            (char_id, f"{stem_str}h{h}") in active_keys
            and f"costumes/{char_id:02d}/{stem_str}h{h}" not in preserved_rels
            for h in range(1, 4)
        )
        if (char_id, stem_str) in active_keys or foreign_hair:
            has_own_hair = any(
                (char_id, f"{stem_str}h{h}") in active_keys
                and f"costumes/{char_id:02d}/{stem_str}h{h}" in preserved_rels
                for h in range(1, 4)
            )
            if has_own_hair:
                raise ValueError(
                    f"{stem}: preserved stock variant costumes/{char_id:02d}/{stem_str} "
                    f"conflicts with another active mod while a dependent hairstyle is installed"
                )
            continue
        stock_keys.add((char_id, stem_str))
        base_rel[stem] = Path("costumes", f"{char_id:02d}", stem_str)

    planned = []
    for stem, host in primaries:
        char_id, _ = FIGHTERS[host]
        reserve_pair(host, char_id)
        if stem in base_rel:
            rel_stem = base_rel[stem]
        else:
            slot = allocate_primary_slot(next_slot, occupied, char_id)
            while slot is not None and (char_id, f"{slot:02d}") in active_keys:
                slot = allocate_primary_slot(next_slot, occupied, char_id)
            if slot is None:
                raise ValueError(f"fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra slots")
            rel_stem = Path("costumes", f"{char_id:02d}", f"{slot:02d}")
            base_rel[stem] = rel_stem
        planned.append((stem, host, rel_stem))

    for stem, host in stock_bases:
        char_id, _ = FIGHTERS[host]
        stock_group, col = DISC_STOCK_VARIANTS[stem]
        if stem in base_rel:
            rel_stem = base_rel[stem]
        else:
            for candidate in range(col, MAX_STOCK_EXTRAS):
                target_stem = f"s{stock_group:02d}_{candidate}"
                key = (char_id, target_stem)
                if key not in stock_keys and (candidate == col or key not in reserved_stock):
                    stock_keys.add(key)
                    rel_stem = Path("costumes", f"{char_id:02d}", target_stem)
                    base_rel[stem] = rel_stem
                    break
            else:
                raise ValueError(f"{stem}: no free variant column on {host} stock group {stock_group}")
        reserve_pair(host, char_id)
        planned.append((stem, host, rel_stem))

    for stem, host in variants:
        parent, col = DISC_VARIANT_OF[stem]
        if parent not in base_rel:
            raise ValueError(f"variant {stem} references missing parent {parent}")
        char_id, _ = FIGHTERS[host]
        parent_rel = base_rel[parent]
        target_stem = f"{parent_rel.name}_{col}"
        if (char_id, target_stem) in active_keys:
            raise ValueError(
                f"{stem}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
            )
        reserve_pair(host, char_id)
        rel_stem = parent_rel.with_name(target_stem)
        base_rel[stem] = rel_stem
        planned.append((stem, host, rel_stem))

    for stem, host in hairs:
        parent, hair_idx = DISC_HAIR_OF[stem]
        if parent not in base_rel:
            raise ValueError(f"hairstyle {stem} references missing parent {parent}")
        char_id, _ = FIGHTERS[host]
        parent_rel = base_rel[parent]
        for dep in _hair_predecessors(stem)[1:]:
            if dep not in selected:
                dep_h = DISC_HAIR_OF[dep][1]
                expected = parent_rel.with_name(f"{parent_rel.name}h{dep_h}")
                if preserve.get(dep) != expected:
                    raise ValueError(f"hairstyle {stem} requires hairstyle {dep} to be installed first")
        target_stem = f"{parent_rel.name}h{hair_idx}"
        if (char_id, target_stem) in active_keys:
            raise ValueError(
                f"{stem}: target costumes/{char_id:02d}/{target_stem} conflicts with another active mod"
            )
        reserve_pair(host, char_id)
        planned.append((stem, host, parent_rel.with_name(target_stem)))

    seen = set()
    for stem, _host, rel_stem in planned:
        if rel_stem in seen:
            raise ValueError(f"duplicate target stem {rel_stem} for {stem}")
        seen.add(rel_stem)
    return planned


def load_stock_templates(disc_dir, hosts):
    """Read and decrypt `<host>00.{xpr,cat}` templates from DOA2U's datahdd2.afs."""
    hdd2 = resolve_disc_file(disc_dir, "DOA2/datahdd2.afs")
    if hdd2 is None:
        raise FileNotFoundError(f"{Path(disc_dir) / 'DOA2' / 'datahdd2.afs'} not found; build the DOA2U game first")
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


def _load_stock_offsets(disc_dir, hosts):
    """Load full 14-joint stock offsets per host when datahdd2.afs is available."""
    if resolve_disc_file(disc_dir, "DOA2/datahdd2.afs") is None:
        return {}
    offsets = {}
    for host in sorted(set(hosts)):
        try:
            offsets[host] = load_stock_host_data(disc_dir, [host])[1][host]
        except (KeyError, ValueError):
            continue
    return offsets


def _convert_worker(task):
    label, src_xpr, src_cat, stock_xpr, stock_cat, allow_big_xpr, stock_offsets = task
    try:
        out_xpr, out_cat = convert_doa3_pair(
            src_xpr,
            src_cat,
            stock_xpr,
            stock_cat,
            allow_big_xpr=allow_big_xpr,
            stock_offsets=stock_offsets,
        )
        return label, out_xpr, add_land_gravity(out_cat, stock_cat), None
    except Exception:
        return label, None, None, traceback.format_exc()


def import_booster(disc_dir, out_dir, *, only=None, jobs=4, include_duplicates=False):
    """Convert DOA3 Booster Pack costumes from DOA2U's datadvd.afs into `out_dir`."""
    require_numpy()
    disc_dir = Path(disc_dir)
    out_dir = Path(out_dir)
    dvd = resolve_disc_file(disc_dir, "DOA2/datadvd.afs")
    if dvd is None:
        raise FileNotFoundError(f"{disc_dir / 'DOA2' / 'datadvd.afs'} not found; build the DOA2U game first")

    with AfsReader.open_file(dvd) as afs:
        raw_pairs = {
            stem: (afs.read(xpr_i), afs.read(cat_i))
            for stem, xpr_i, cat_i in afs.iter_pairs("xpr", "cat")
            if BOOSTER_PATTERN.fullmatch(stem)
        }

    booster_mod_names = {f"doa3-{s}" for s in raw_pairs}
    all_primary = find_mod_primary_slots(out_dir)
    existing_mods = {k: v for k, v in all_primary.items() if k not in booster_mod_names}
    leo_id = FIGHTERS["leo"][0]
    has_leo03 = "leo03" in existing_mods and existing_mods["leo03"][0] == leo_id
    owned_by_booster = {}
    owned_primary_slots = {}
    for raw in raw_pairs:
        m = f"doa3-{raw}"
        owned = _load_manifest(out_dir / m)
        if owned:
            owned_by_booster[m] = list(owned.values())
            host = host_of_doa3(raw)
            if host is not None:
                ps = _manifest_primary_slot(out_dir / m, raw, FIGHTERS[host][0])
                if ps is not None:
                    owned_primary_slots[m] = ps

    # Narrow requested stems BEFORE reserving capacity so unrelated full fighters
    # do not fail a filtered --only run.
    if only:
        wanted = {n.lower() for n in only}
        selected_stems = {
            s for s in raw_pairs
            if s in wanted or f"doa3-{s}" in wanted
        }
        # If --only selects baya1 without leo03 installed, either bind to an already-installed
        # manifest-owned doa3-baya0 primary or auto-include baya0 so baya1 is never orphaned.
        if "baya1" in selected_stems and not has_leo03 and "baya0" not in selected_stems:
            if "doa3-baya0" in owned_primary_slots:
                existing_mods["doa3-baya0"] = owned_primary_slots["doa3-baya0"]
            elif "baya0" in raw_pairs:
                selected_stems.add("baya0")
    else:
        selected_stems = set(raw_pairs.keys())

    # A default run never plans stock duplicates, so installed ones were opted into: keep whole ones.
    # It cannot restore a broken one, and keeping that would make every rebuild retry.
    kept = set() if only or include_duplicates else {
        m for m in BOOSTER_STOCK_DUPES & owned_by_booster.keys()
        if all(_primary_installed(out_dir, m, rel) for rel in owned_by_booster[m])
    }

    # Only exclude manifest-proven files for the booster mods being planned;
    # manifestless folders with matching names stay counted and protected.
    selected_mods = {f"doa3-{s}" for s in selected_stems}
    ignore_rel = {
        m: rels for m, rels in owned_by_booster.items()
        if m not in kept and ((not only) or (m in selected_mods))
    }
    existing_next = next_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_occ = occupied_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_pairs = extra_pair_counts_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_keys = active_costume_keys_in(out_dir, ignore_rel_by_mod=ignore_rel)

    planned = plan_booster_layout(
        selected_stems,
        existing_next_slots=existing_next,
        existing_mod_slots=existing_mods,
        include_duplicates=include_duplicates,
        existing_occupied_slots=existing_occ,
        existing_pair_counts=existing_pairs,
        preserve_primary_slots=owned_primary_slots,
        existing_active_keys=existing_keys,
    )
    plan_by_name = {p[0]: p for p in planned}
    variant_parents = {}
    if "doa3-baya1" in plan_by_name and not has_leo03:
        if "doa3-baya0" in plan_by_name:
            variant_parents["doa3-baya1"] = ("doa3-baya0", plan_by_name["doa3-baya0"][2])
        elif "doa3-baya0" in existing_mods:
            c0, s0 = existing_mods["doa3-baya0"]
            variant_parents["doa3-baya1"] = ("doa3-baya0", Path("costumes", f"{c0:02d}", f"{s0:02d}"))

    if not planned:
        if not only:
            for mod_name in booster_mod_names - kept:
                _remove_owned_mod_files(out_dir, mod_name)
        print("No matching DOA3 Booster Pack costumes to import.")
        return 0

    hosts = [host for _, host, _, _ in planned]
    templates = load_stock_templates(disc_dir, hosts)
    stock_offsets = _load_stock_offsets(disc_dir, hosts)
    tasks = [
        (mod_name, raw_pairs[raw][0], raw_pairs[raw][1], templates[host][0], templates[host][1], False, stock_offsets.get(host))
        for mod_name, host, _, raw in planned
    ]
    results = {label: (xpr, cat, err) for label, xpr, cat, err in run_parallel(_convert_worker, tasks, jobs)}

    written, failed = 0, 0
    failed_names = set()
    planned_names = {mod_name for mod_name, _, _, _ in planned}
    for mod_name, host, rel_stem, raw in planned:
        out_xpr, out_cat, err = results[mod_name]
        if err is not None:
            failed += 1
            failed_names.add(mod_name)
            print(f"{mod_name}: ERROR\n{err}", file=sys.stderr)
            continue
        parent_info = variant_parents.get(mod_name)
        if parent_info is not None:
            parent, parent_rel = parent_info
            if parent in failed_names or not _primary_installed(out_dir, parent, parent_rel):
                failed += 1
                failed_names.add(mod_name)
                print(
                    f"{mod_name}: ERROR: required primary costume {parent} is not installed",
                    file=sys.stderr,
                )
                continue
        mod_dir = safe_mod_dir(out_dir, mod_name)
        prev_owned = _load_manifest(mod_dir)
        owned_rel_set = set(prev_owned.values())
        new_rel_posix = rel_stem.as_posix()
        conflict = [
            f for f in _pair_files(rel_stem)
            if (mod_dir / f).exists() and new_rel_posix not in owned_rel_set
        ]
        if conflict:
            failed += 1
            failed_names.add(mod_name)
            print(
                f"{mod_name}: ERROR: refusing to overwrite unowned file {mod_dir / conflict[0]}",
                file=sys.stderr,
            )
            continue
        remove = []
        for old_rel in prev_owned.values():
            if old_rel != new_rel_posix:
                remove.extend(_pair_files(old_rel))
        new_files = {
            rel_stem.with_suffix(".xpr"): out_xpr,
            rel_stem.with_suffix(".cat"): out_cat,
            MANIFEST_REL: _manifest_bytes({raw: new_rel_posix}),
        }
        try:
            publish_mod_files(out_dir, mod_name, new_files, remove_paths=remove)
        except OSError as error:
            failed += 1
            failed_names.add(mod_name)
            print(f"{mod_name}: ERROR: {error}", file=sys.stderr)
            continue
        written += 1
        print(f"{mod_name}: {host} -> {new_rel_posix} ({len(out_xpr)} xpr, {len(out_cat)} cat)")
    if not only and failed == 0:
        for mod_name in booster_mod_names - planned_names - kept:
            _remove_owned_mod_files(out_dir, mod_name)
    print(f"Imported {written} DOA3 Booster Pack costume(s) into {out_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def import_pairs(pairs, mod_name, disc_dir, out_dir, *, jobs=4, partial=False):
    """Convert arbitrary DOA3 (stem, host, xpr_bytes, cat_bytes) pairs into `mods/<mod_name>/costumes/`."""
    require_numpy()
    out_dir = Path(out_dir)
    mod_dir = safe_mod_dir(out_dir, mod_name)
    if not pairs:
        print(f"No playable DOA3 costume pairs found for {mod_name}.")
        return 0 if partial else 1

    seen_stems = set()
    for stem, *_ in pairs:
        low = stem.lower()
        if low in seen_stems:
            raise ValueError(f"duplicate costume stem {low!r}")
        seen_stems.add(low)

    prev_owned = _load_manifest(mod_dir)
    # On filtered (--only) updates, keep existing files in occupied/pair_counts so
    # reused slots are never handed to another stem; on full updates, free only
    # previously importer-owned stems.
    ignore_rel = {mod_name: list(prev_owned.values())} if (not partial and prev_owned) else None

    next_slot = next_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    occupied = occupied_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    merged_pairs = active_costume_pairs_in(out_dir, ignore_rel_by_mod=ignore_rel)
    pair_counts = {c: len(stems) for c, stems in merged_pairs.items()}

    hosts = [host for _, host, _, _ in pairs]
    templates = load_stock_templates(disc_dir, hosts)
    stock_offsets = _load_stock_offsets(disc_dir, hosts)
    tasks = [
        (stem, xpr, cat, templates[host][0], templates[host][1], True, stock_offsets.get(host))
        for stem, host, xpr, cat in pairs
    ]
    results = run_parallel(_convert_worker, tasks, jobs)

    # Pre-reserve valid manifest-owned slots for retained stems on both full and
    # filtered refreshes so Remember Picks stays stable and broken pairs repair in place.
    reused_rel = {}
    claimed_slots = {}
    for idx, (stem, host, _, _) in enumerate(pairs):
        low = stem.lower()
        char_id, _ = FIGHTERS[host]
        if low not in prev_owned:
            continue
        cand = Path(prev_owned[low])
        stem_str = cand.stem.lower()
        if cand.parent.name != f"{char_id:02d}" or not is_canonical_primary_stem(stem_str):
            continue
        slot = int(stem_str)
        if slot in claimed_slots.get(char_id, ()):
            continue
        if partial:
            has_local = (mod_dir / cand).with_suffix(".xpr").is_file() or (mod_dir / cand).with_suffix(".cat").is_file()
            can_reuse = has_local or slot not in occupied.get(char_id, ())
        else:
            can_reuse = slot not in occupied.get(char_id, ())
        if can_reuse:
            reused_rel[idx] = cand
            claimed_slots.setdefault(char_id, set()).add(slot)
            occupied.setdefault(char_id, set()).add(slot)

    owned_rel_set = set(prev_owned.values())
    ready, failed = [], 0
    for idx, ((stem, host, _, _), (_label, out_xpr, out_cat, err)) in enumerate(zip(pairs, results)):
        if err is not None:
            failed += 1
            print(f"{stem}: ERROR\n{err}", file=sys.stderr)
            continue
        char_id, _ = FIGHTERS[host]
        reused = reused_rel.get(idx)
        if reused is not None:
            already_counted = partial and (reused.stem.lower() in merged_pairs.get(char_id, ()))
            if not already_counted:
                if pair_counts.get(char_id, 0) >= MAX_EXTRA_SLOTS:
                    failed += 1
                    print(
                        f"{stem}: fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra costume pairs",
                        file=sys.stderr,
                    )
                    continue
                pair_counts[char_id] = pair_counts.get(char_id, 0) + 1
                merged_pairs.setdefault(char_id, set()).add(reused.stem.lower())
            rel_stem = reused
        else:
            if pair_counts.get(char_id, 0) >= MAX_EXTRA_SLOTS:
                failed += 1
                print(
                    f"{stem}: fighter {host} ({char_id:02d}) exceeded {MAX_EXTRA_SLOTS} extra costume pairs",
                    file=sys.stderr,
                )
                continue
            slot = allocate_primary_slot(next_slot, occupied, char_id)
            if slot is None:
                failed += 1
                print(
                    f"{stem}: fighter {host} ({char_id:02d}) has no free extra slots (limit {MAX_EXTRA_SLOTS})",
                    file=sys.stderr,
                )
                continue
            rel_stem = Path("costumes", f"{char_id:02d}", f"{slot:02d}")
            pair_counts[char_id] = pair_counts.get(char_id, 0) + 1
            merged_pairs.setdefault(char_id, set()).add(f"{slot:02d}")
        rel_posix = rel_stem.as_posix()
        conflict = [
            f for f in _pair_files(rel_stem)
            if (mod_dir / f).exists() and rel_posix not in owned_rel_set
        ]
        if conflict:
            failed += 1
            print(
                f"{stem}: ERROR: refusing to overwrite unowned file {mod_dir / conflict[0]}",
                file=sys.stderr,
            )
            continue
        ready.append((stem.lower(), host, rel_stem, out_xpr, out_cat))

    if failed > 0 and mod_dir.is_dir():
        print(f"Kept existing {mod_dir} intact because {failed} costume(s) failed.", file=sys.stderr)
        return 1
    if not ready:
        return 1 if failed else 0

    new_stems = dict(prev_owned) if partial else {}
    new_files = {}
    for stem, _host, rel_stem, out_xpr, out_cat in ready:
        new_stems[stem] = rel_stem.as_posix()
        new_files[rel_stem.with_suffix(".xpr")] = out_xpr
        new_files[rel_stem.with_suffix(".cat")] = out_cat
    new_files[MANIFEST_REL] = _manifest_bytes(new_stems)

    remove = []
    kept_rels = set(new_stems.values())
    if not partial:
        for old_rel in prev_owned.values():
            if old_rel not in kept_rels:
                remove.extend(_pair_files(old_rel))
    else:
        for stem, _host, rel_stem, _x, _c in ready:
            old_rel = prev_owned.get(stem)
            if old_rel and old_rel != rel_stem.as_posix() and old_rel not in kept_rels:
                remove.extend(_pair_files(old_rel))

    publish_mod_files(out_dir, mod_name, new_files, remove_paths=remove)
    for stem, host, rel_stem, out_xpr, out_cat in ready:
        print(f"{stem}: {host} -> {mod_name}/{rel_stem.as_posix()} ({len(out_xpr)} xpr, {len(out_cat)} cat)")
    print(f"Imported {len(ready)} DOA3 costume(s) into {mod_dir}" + (f" ({failed} failed)" if failed else ""))
    return 1 if failed else 0


def collect_folder_pairs(folder, only=None):
    """Collect (stem, host, xpr_bytes, cat_bytes) pairs from a host directory."""
    folder = Path(folder)
    if not folder.is_dir():
        raise FileNotFoundError(f"folder not found: {folder}")
    wanted = {n.lower() for n in only} if only else None
    pairs = []
    seen_paths = {}
    xprs = []
    cats = {}
    for path in folder.rglob("*"):
        suffix = path.suffix.lower()
        if suffix not in (".cat", ".xpr") or not path.is_file():
            continue
        if suffix == ".xpr":
            xprs.append(path)
        else:
            key = (path.parent, path.stem.lower())
            if key in cats:
                raise ValueError(f"duplicate costume stem {key[1]!r}: {cats[key]} and {path}")
            cats[key] = path
    for xpr_path in sorted(xprs, key=lambda p: (p.stem.lower(), p.as_posix().lower())):
        cat_path = cats.get((xpr_path.parent, xpr_path.stem.lower()))
        if cat_path is None:
            continue
        stem = xpr_path.stem.lower()
        if wanted is not None and stem not in wanted:
            continue
        host = host_of_doa3(stem)
        if host is None:
            continue
        if stem in seen_paths:
            raise ValueError(f"duplicate costume stem {stem!r}: {seen_paths[stem]} and {xpr_path}")
        seen_paths[stem] = xpr_path
        pairs.append((stem, host, xpr_path.read_bytes(), cat_path.read_bytes()))
    return pairs


def collect_doa3_disc_pairs(source_path, only=None):
    """Collect (stem, host, xpr_bytes, cat_bytes) pairs from a DOA3 ISO or extracted disc."""
    source = open_source(str(source_path))
    try:
        if detect(source) != "doa3":
            raise ValueError("Choose a Dead or Alive 3 ISO or extracted disc folder")
        wanted = {n.lower() for n in only} if only is not None else None
        pairs = []
        with AfsReader.open_disc(source, "loadfile.afs") as afs:
            for stem, xpr_i, cat_i in afs.iter_pairs("xpr", "cat"):
                if wanted is not None and stem not in wanted:
                    continue
                host = host_of_doa3(stem)
                if host is not None:
                    pairs.append((stem, host, afs.read(xpr_i), afs.read(cat_i)))
        return pairs
    finally:
        source.close()


def _expand_disc_only_stems(only, installed_owned):
    """Expand `--only` stems with missing or misplaced required parent/lower-hair predecessors."""
    wanted = {n.lower() for n in only}
    for stem in list(wanted):
        for dep in _hair_predecessors(stem):
            if dep not in wanted and _installed_dependency_rel(dep, installed_owned) is None:
                wanted.add(dep)
    return wanted


def import_doa3_disc(
    source_path,
    disc_dir,
    out_dir,
    *,
    mod_name="doa3-disc",
    only=None,
    jobs=4,
    include_duplicates=False,
):
    """Convert curated DOA3 disc (`loadfile.afs`) costumes into `out_dir/<mod_name>/costumes/`."""
    require_numpy()
    out_dir = Path(out_dir)
    mod_dir = safe_mod_dir(out_dir, mod_name)
    with _mod_write_lock(out_dir, mod_name):
        return _import_doa3_disc_locked(
            source_path,
            disc_dir,
            out_dir,
            mod_dir,
            mod_name=mod_name,
            only=only,
            jobs=jobs,
            include_duplicates=include_duplicates,
        )


def _import_doa3_disc_locked(
    source_path,
    disc_dir,
    out_dir,
    mod_dir,
    *,
    mod_name,
    only,
    jobs,
    include_duplicates,
):
    prev_owned = _load_manifest(mod_dir)
    installed_owned = {
        stem: rel for stem, rel in prev_owned.items()
        if (mod_dir / rel).with_suffix(".xpr").is_file()
        and (mod_dir / rel).with_suffix(".cat").is_file()
    }

    partial = bool(only)
    if partial:
        wanted = _expand_disc_only_stems(only, installed_owned)
        pairs = collect_doa3_disc_pairs(source_path, only=wanted)
    else:
        wanted = DISC_DEFAULT_STEMS | DISC_DUPLICATE_STEMS if include_duplicates else DISC_DEFAULT_STEMS
        pairs = collect_doa3_disc_pairs(source_path, only=wanted)

    if not pairs:
        print(f"No playable DOA3 costume pairs found for {mod_name}.")
        return 0 if partial else 1

    pair_by_stem = {stem.lower(): (host, xpr, cat) for stem, host, xpr, cat in pairs}
    selected_stems = set(pair_by_stem.keys())
    if partial:
        ignore_rels = [prev_owned[s] for s in selected_stems if s in prev_owned]
        ignore_rel = {mod_name: ignore_rels} if ignore_rels else None
    else:
        ignore_rel = {mod_name: list(prev_owned.values())} if prev_owned else None

    existing_next = next_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_occ = occupied_slots_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_pairs = extra_pair_counts_in(out_dir, ignore_rel_by_mod=ignore_rel)
    existing_keys = active_costume_keys_in(out_dir, ignore_rel_by_mod=ignore_rel)
    # Full refresh deletes every unselected owned file, so only selected stems survive publication.
    preserve_stems = {
        s: rel for s, rel in prev_owned.items()
        if s in selected_stems or (partial and s in installed_owned)
    }

    planned = plan_doa3_disc_layout(
        selected_stems,
        include_duplicates=include_duplicates,
        explicit_stems=selected_stems if partial else None,
        existing_next_slots=existing_next,
        existing_occupied_slots=existing_occ,
        existing_pair_counts=existing_pairs,
        existing_active_keys=existing_keys,
        preserve_stems=preserve_stems,
    )
    if not planned:
        print(f"No matching DOA3 disc costumes to import for {mod_name}.")
        return 0

    hosts = [host for _stem, host, _rel in planned]
    templates = load_stock_templates(disc_dir, hosts)
    stock_offsets = _load_stock_offsets(disc_dir, hosts)
    tasks = [
        (stem, pair_by_stem[stem][1], pair_by_stem[stem][2], templates[host][0], templates[host][1], True, stock_offsets.get(host))
        for stem, host, _rel in planned
    ]
    results = {label: (xpr, cat, err) for label, xpr, cat, err in run_parallel(_convert_worker, tasks, jobs)}

    owned_rel_set = set(prev_owned.values())
    ready, failed = [], 0
    for stem, host, rel_stem in planned:
        out_xpr, out_cat, err = results[stem]
        if err is not None:
            failed += 1
            print(f"{stem}: ERROR\n{err}", file=sys.stderr)
            continue
        rel_posix = rel_stem.as_posix()
        conflict = [
            f for f in _pair_files(rel_stem)
            if (mod_dir / f).exists() and rel_posix not in owned_rel_set
        ]
        if conflict:
            failed += 1
            print(
                f"{stem}: ERROR: refusing to overwrite unowned file {mod_dir / conflict[0]}",
                file=sys.stderr,
            )
            continue
        ready.append((stem, host, rel_stem, out_xpr, out_cat))

    if failed > 0:
        if mod_dir.is_dir():
            print(f"Kept existing {mod_dir} intact because {failed} costume(s) failed.", file=sys.stderr)
        return 1
    if not ready:
        return 0

    new_stems = dict(prev_owned) if partial else {}
    new_files = {}
    for stem, _host, rel_stem, out_xpr, out_cat in ready:
        new_stems[stem] = rel_stem.as_posix()
        new_files[rel_stem.with_suffix(".xpr")] = out_xpr
        new_files[rel_stem.with_suffix(".cat")] = out_cat
    new_files[MANIFEST_REL] = _manifest_bytes(new_stems)

    remove = []
    kept_rels = set(new_stems.values())
    if not partial:
        for old_rel in prev_owned.values():
            if old_rel not in kept_rels:
                remove.extend(_pair_files(old_rel))
    else:
        for stem, _host, rel_stem, _x, _c in ready:
            old_rel = prev_owned.get(stem)
            if old_rel and old_rel != rel_stem.as_posix() and old_rel not in kept_rels:
                remove.extend(_pair_files(old_rel))

    receipt = None
    if mod_name == "doa3-disc":
        path = out_dir / DOA3_DISC_RECEIPT
        payload = {"layout": DOA3_DISC_LAYOUT}
        if include_duplicates:
            payload["include_duplicates"] = True
        layout = (json.dumps(payload) + "\n").encode("utf-8")
        if not partial:
            receipt = (DOA3_DISC_RECEIPT, layout)
        elif path.is_symlink() or (path.exists() and not _receipt_matches_current_layout(path)):
            # A filtered import cannot certify a mixed-version installation.
            receipt = (DOA3_DISC_RECEIPT, None)
    publish_mod_files(out_dir, mod_name, new_files, remove_paths=remove, receipt=receipt)
    for stem, host, rel_stem, out_xpr, out_cat in ready:
        print(f"{stem}: {host} -> {mod_name}/{rel_stem.as_posix()} ({len(out_xpr)} xpr, {len(out_cat)} cat)")
    print(f"Imported {len(ready)} DOA3 costume(s) into {mod_dir}")
    return 0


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
    parser.add_argument("--jobs", type=int, default=min(12, os.cpu_count() or 1), help="parallel worker count")
    parser.add_argument("--include-duplicates", action="store_true",
                        help="also import DOA3 Booster or disc costumes that duplicate stock DOA2U or DOA4 outfits")
    args = parser.parse_args(argv)
    if Path(args.out).resolve() == (ROOT / "mods").resolve() and refuse_if_running(ROOT):
        return RUNNING_EXIT

    try:
        if args.folder:
            mod_name = args.name or Path(args.folder).resolve().name
            _reject_path_overlap(args.folder, safe_mod_dir(args.out, mod_name))
            pairs = collect_folder_pairs(args.folder, only=args.only)
            return import_pairs(pairs, mod_name, args.disc, args.out, jobs=args.jobs, partial=bool(args.only))
        if args.doa3:
            mod_name = args.name or "doa3-disc"
            return import_doa3_disc(
                args.doa3,
                args.disc,
                args.out,
                mod_name=mod_name,
                only=args.only,
                jobs=args.jobs,
                include_duplicates=args.include_duplicates,
            )
        return import_booster(
            args.disc, args.out, only=args.only, jobs=args.jobs,
            include_duplicates=args.include_duplicates,
        )
    except (OSError, ValueError, KeyError, ImportError) as error:
        print(f"DOA3 costume import failed: {error}", file=sys.stderr)
        return PACKAGES_EXIT if isinstance(error, ImportError) else 1


if __name__ == "__main__":
    sys.exit(main())
