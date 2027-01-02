# SPDX-License-Identifier: GPL-3.0-or-later
"""Unit tests for tools/lift_parallel.py."""
import json
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace

import decomp_audit
import lift_parallel

try:
    lift_parallel._ensure_lifter_path()
    from tools.recomp.disasm import Disassembler
    from tools.recomp.translator import FunctionTranslator
    _HAS_LIFTER = True
except ImportError:
    Disassembler = FunctionTranslator = None
    _HAS_LIFTER = False


class LiftParallelManualTests(unittest.TestCase):
    def test_load_manual_functions_accepts_list_objects_and_pinned_map(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)

            bare = root / "bare.json"
            bare.write_text(json.dumps(["0x00283EA0", 0x00283FC0]), encoding="utf-8")
            addrs, pinned = lift_parallel.load_manual_functions(bare)
            self.assertEqual(addrs, {0x00283EA0, 0x00283FC0})
            self.assertEqual(pinned, {})

            objs = root / "objs.json"
            objs.write_text(
                json.dumps([{"start": "0x00284260"}, {"address": "0x002842C0"}]),
                encoding="utf-8",
            )
            addrs, pinned = lift_parallel.load_manual_functions(objs)
            self.assertEqual(addrs, {0x00284260, 0x002842C0})
            self.assertEqual(pinned, {})

            mapping = root / "map.json"
            mapping.write_text(
                json.dumps({"0x00286790": "sphere_in_view_cone", "0x00286C00": ""}),
                encoding="utf-8",
            )
            addrs, pinned = lift_parallel.load_manual_functions(mapping)
            self.assertEqual(addrs, {0x00286790, 0x00286C00})
            self.assertEqual(pinned, {0x00286790: "sphere_in_view_cone"})

            self.assertEqual(lift_parallel.load_manual_functions(None), (set(), {}))

    def test_translate_slice_skips_manual_functions_and_forwards_set(self):
        translated_calls = []

        class FakeLifter:
            def __init__(self):
                self.manual_functions = set()
                self.referenced_calls = {}
                self.unimplemented = {}

        class FakeFT:
            def __init__(self):
                self.lifter = FakeLifter()
                self.owned_function_starts = set()
                self._recovered_cfg = {}
                self.coalesced_function_starts = set()
                self._flag_tag_functions = set()

            def translate_function(self, addr, info):
                translated_calls.append((addr, set(self.lifter.manual_functions)))
                return f"void {info['name']}(void) {{}}"

        old_ft = lift_parallel._WORKER_FT
        old_funcs = lift_parallel._WORKER_FUNCS
        try:
            lift_parallel._WORKER_FT = FakeFT()
            lift_parallel._WORKER_FUNCS = {
                0x00020000: {"name": "sub_00020000"},
                0x00020100: {"name": "sub_00020100"},
            }
            payload = (
                [0x00020000, 0x00020100],
                {},
                set(),
                {},
                set(),
                set(),
                None,
                frozenset(),
                None,
                None,
                None,
                frozenset({0x00020100}),
            )
            translated, _, _ = lift_parallel._translate_slice(payload)
        finally:
            lift_parallel._WORKER_FT = old_ft
            lift_parallel._WORKER_FUNCS = old_funcs

        self.assertEqual(list(translated.keys()), [0x00020000])
        self.assertEqual(translated_calls, [(0x00020000, {0x00020100})])

    def test_decomp_audit_export_roundtrips_into_lift_parallel(self):
        with tempfile.TemporaryDirectory() as tmp:
            out = Path(tmp) / "manual.json"
            rc = decomp_audit.main(
                ["--export-manual", str(out), "--groups", "render_state,render_draw"]
            )
            self.assertEqual(rc, 0)
            addrs, pinned = lift_parallel.load_manual_functions(out)
        self.assertEqual(
            addrs,
            {
                0x00286790,
                0x00286C00,
                0x00286D30,
                0x00287000,
                0x00288A00,
                0x00288AA0,
                0x00288E40,
            },
        )
        self.assertEqual(pinned, {})


BASE = 0x10000


def translator(code, ends):
    func_db = {start: {"_addr": start, "end": end} for start, end in ends.items()}
    ft = FunctionTranslator(code, func_db, {}, {}, {}, seh_prolog=0, seh_epilog=0)
    ft._read_func_bytes = lambda start, end: code[start - BASE:end - BASE]
    return ft


class LiftParallelPassTests(unittest.TestCase):
    def setUp(self):
        self.addCleanup(setattr, lift_parallel, "_WORKER_FT", lift_parallel._WORKER_FT)
        self.addCleanup(setattr, lift_parallel, "_WORKER_FUNCS",
                        lift_parallel._WORKER_FUNCS)

    def use_worker(self, ft):
        lift_parallel._WORKER_FT = ft
        lift_parallel._WORKER_FUNCS = ft.func_db

    @unittest.skipUnless(_HAS_LIFTER, "pinned lifter and capstone not installed")
    def test_replayed_decode_matches_capstone(self):
        code = bytes.fromhex("b801000000" "31c0" "c3")  # mov eax,1; xor; ret
        disasm = Disassembler()
        first = disasm.disassemble_function(code, BASE, BASE + len(code))
        calls = [0]
        raw_cs = disasm._cs

        class CountingCs:
            def __getattr__(self, name):
                return getattr(raw_cs, name)

            def disasm(self, data, start):
                calls[0] += 1
                return raw_cs.disasm(data, start)

        disasm._cs = lift_parallel._ReplayCs(CountingCs(), disasm._decoded)
        again = disasm.disassemble_function(code, BASE, BASE + len(code))
        self.assertEqual(again, first)
        self.assertIs(again[0], first[0])
        self.assertEqual(calls[0], 0)
        # A range that cuts a cached instruction, and a start inside one, must fall back to Capstone.
        for offset, end in ((0, 6), (1, len(code))):
            before = calls[0]
            self.assertEqual(
                disasm.disassemble_function(code[offset:end], BASE + offset, BASE + end),
                Disassembler().disassemble_function(
                    code[offset:end], BASE + offset, BASE + end))
            self.assertGreater(calls[0], before)

    @unittest.skipUnless(_HAS_LIFTER, "pinned lifter and capstone not installed")
    def test_scan_marks_only_split_switches_for_ownership(self):
        jmp = "ff248500000200"  # jmp [eax*4 + 0x20000]
        code = bytes.fromhex("7410" + jmp + "7400" + jmp)
        ft = translator(code, {BASE: BASE + 9, BASE + 9: BASE + 18})
        self.use_worker(ft)

        scan = lift_parallel._scan_slice([BASE, BASE + 9])

        self.assertTrue(scan[(BASE, BASE + 9)][3])
        self.assertFalse(scan[(BASE + 9, BASE + 18)][3])
        self.assertEqual([i.address for i in scan[(BASE, BASE + 9)][2]], [BASE + 2])

    @unittest.skipUnless(_HAS_LIFTER, "pinned lifter and capstone not installed")
    def test_parallel_flag_plan_matches_upstream(self):
        # call f1; je; ret   /   f1: cmp eax,ebx; ret
        code = bytes.fromhex("e80b000000" "7400" "c3" + "90" * 8 + "39d8" "c3")
        ends = {BASE: BASE + 8, BASE + 16: BASE + 19}
        expected = translator(code, ends)._flag_boundaries()
        self.assertEqual(expected[3], {BASE})
        self.use_worker(translator(code, ends))

        scanned = lift_parallel._flag_slice((list(ends), {}))
        parent = translator(code, ends)

        self.assertEqual(lift_parallel._flag_plan(parent, scanned), expected)

    def test_table_candidates_and_rejections(self):
        def jmp(table):
            return SimpleNamespace(operands=[SimpleNamespace(mem_disp=table)])

        func_db = {0x100: {"end": 0x110}, 0x200: {"end": 0x210},
                   0x300: {"end": 0x400}, 0x400: {"end": 0x410}}
        scan_map = {(0x100, 0x110): (0, 0, [jmp(0x120)]),
                    (0x200, 0x210): (0, 0, [jmp(0x900)]),  # table elsewhere
                    (0x300, 0x400): (0, 0, [jmp(0x3F0)])}  # no gap
        items = lift_parallel._table_candidates(func_db, scan_map, set())
        self.assertEqual(items, [(0x100, 0x110, 0x200)])
        self.assertEqual(
            lift_parallel._table_candidates(func_db, scan_map, {0x100}), [])

        def recover(end, tables):
            return lambda *args: ([SimpleNamespace(end_address=end)], tables, set())

        for end, tables, dropped in ((0x180, {0x120: []}, False),
                                     (0x180, {}, True), (0x110, {0x120: []}, True)):
            lift_parallel._WORKER_FT = SimpleNamespace(_recover_cfg=recover(end, tables))
            self.assertEqual(lift_parallel._table_slice(items),
                             {(0x100, 0x200)} if dropped else set())


if __name__ == "__main__":
    unittest.main()
