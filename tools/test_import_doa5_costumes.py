# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests for the DOA5 importer's slot planning and mod folder, with the conversion stubbed out."""
import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest import mock

import costume_format
import import_doa5_costumes as importer
from costume_doa5_data import Costume


class ModsTest(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.mods = Path(folder.name)


class PlanTest(ModsTest):
    def pair(self, mod, stem):
        path = self.mods / mod / "costumes" / stem
        path.parent.mkdir(parents=True, exist_ok=True)
        path.with_suffix(".xpr").write_bytes(b"x")
        path.with_suffix(".cat").write_bytes(b"c")

    def manifest(self, fighter, stems):
        path = self.mods / f"doa5-{fighter}" / importer.MANIFEST_REL
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps({"stems": stems}), encoding="utf-8")

    def test_new_costumes_follow_other_mods_and_old_ones_stay(self):
        self.pair("other", "05/00")
        self.manifest("kas", {"kas03": "costumes/05/07", "kas04": "costumes/05/00", "kas05": "costumes/05/../9"})
        plan = importer.plan_slots(["kas01", "kas03", "kas04", "kas05", "hyt00", "ein00"], self.mods)
        self.assertEqual(plan["kas03"], (5, 7))
        # 04's slot went to another mod, and 05's entry is damaged: both move on.
        self.assertEqual([plan[n] for n in ("kas01", "kas04", "kas05")], [(5, 8), (5, 9), (5, 10)])
        self.assertEqual((plan["ein00"], plan["hyt00"]), ((3, 0), (3, 1)))

    def test_colour_variants_count_toward_the_limit(self):
        for col in ("", "_1"):
            self.pair("other", f"05/00{col}")
        names = [f"kas{i:02d}" for i in range(costume_format.MAX_EXTRA_SLOTS - 1)]
        with self.assertRaisesRegex(ValueError, "disable some"):
            importer.plan_slots(names, self.mods)
        self.assertEqual(len(importer.plan_slots(names[1:], self.mods)), len(names) - 1)


class Pool:
    """ProcessPoolExecutor in this process, so the stubs hold."""
    def __init__(self, max_workers, initializer, initargs):
        initializer(*initargs)

    def __enter__(self):
        return self

    def __exit__(self, *_):
        return False

    map = staticmethod(map)


class ImportTest(ModsTest):
    def run_import(self, installed, map_name="a", **options):
        class Game:
            def __init__(self, folder):
                pass

            def costumes(self, number):
                return [Costume(number, i, 100 * number + i) for i in installed.get(number, ())]

            def size(self, body):
                return 10 if body % 100 == 9 else importer.SMALLEST_BODY

            def body(self, costume):
                return costume.body

        def convert(name, models, host, heads):
            if name == "kas02":
                raise ValueError("broken costume")
            if heads:
                host = "2u"
            return b"X" + name.encode(), b"C" + host.encode(), b"M" if name == "hyt00" else b"", [], {f"{map_name}_n.dds": b"N"}

        patches = dict(Game=Game, convert_doa5_costume=convert, ProcessPoolExecutor=Pool, require_numpy=lambda: None,
                       host_inputs=lambda disc, christie, hosts, heads: {h: {"heads": heads} for h in hosts})
        out = io.StringIO()
        with mock.patch.multiple(importer, **patches), contextlib.redirect_stdout(out), contextlib.redirect_stderr(out):
            code = importer.import_doa5("game", self.mods / "disc", self.mods, **options)
        return code, out.getvalue()

    def files(self):
        return {p.relative_to(self.mods).as_posix() for p in self.mods.rglob("*.*") if p.is_file()}

    def test_import_and_reimport(self):
        # 09 is a leftover body of one polygon, and Christie needs an imported Christie.
        code, _ = self.run_import({5: (0, 1, 9), 11: (0,), 20: (0,)}, stock_heads=False)
        self.assertEqual(code, 0)
        self.assertEqual(self.files(), {
            "doa5-kas/costumes/._doa5_manifest.json", "doa5-kas/costumes/05/00.xpr", "doa5-kas/costumes/05/00.cat",
            "doa5-kas/costumes/05/01.xpr", "doa5-kas/costumes/05/01.cat",
            "doa5-kas/materials/kas00/a_n.dds", "doa5-kas/materials/kas01/a_n.dds",
            "doa5-hyt/costumes/._doa5_manifest.json", "doa5-hyt/costumes/03/00.xpr", "doa5-hyt/costumes/03/00.cat",
            "doa5-hyt/costumes/03/00.mcl",
            "doa5-hyt/materials/hyt00/a_n.dds"})
        self.assertEqual((self.mods / "doa5-hyt/costumes/03/00.cat").read_bytes(), b"Cein")
        # DOA2U's heads, the default, go into the same slots.
        self.assertEqual(self.run_import({11: (0,)})[0], 0)
        self.assertEqual((self.mods / "doa5-hyt/costumes/03/00.cat").read_bytes(), b"C2u")
        # A costume that is gone takes its files along; the others keep their slots.
        self.assertEqual(self.run_import({5: (1, 3)}, map_name="b")[0], 0)
        self.assertEqual({f for f in self.files() if "materials/kas" in f},
                         {"doa5-kas/materials/kas01/b_n.dds", "doa5-kas/materials/kas03/b_n.dds"})
        self.assertEqual(importer.installed_stems(self.mods, "kas"), {"kas01": "costumes/05/01", "kas03": "costumes/05/02"})
        self.assertNotIn("doa5-kas/costumes/05/00.xpr", self.files())
        self.assertIn("doa5-hyt/costumes/03/00.xpr", self.files())

    def test_only_keeps_the_rest_and_errors_do_not_stop_it(self):
        self.run_import({5: (0, 1)})
        code, text = self.run_import({5: (0, 1, 2, 3)}, only=["kas02", "KAS03"])
        self.assertEqual(code, 1)
        self.assertIn("broken costume", text)
        self.assertEqual(importer.installed_stems(self.mods, "kas"),
                         {f"kas{i:02d}": f"costumes/05/{i:02d}" for i in range(4)})
        self.assertIn("doa5-kas/costumes/05/03.xpr", self.files())
        with self.assertRaisesRegex(ValueError, "kas77"):
            self.run_import({5: (0,)}, only=["kas77"])


if __name__ == "__main__":
    unittest.main()
