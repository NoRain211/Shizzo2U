# SPDX-License-Identifier: GPL-3.0-or-later
"""tools/launcher_settings_schema.json and the launchers must not drift apart.

The launchers keep built-in copies for when the file is missing, so their sources are read here."""
import ast
import json
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

import run_game
from package_test import PLATFORM_FILES, build_launchers, shipped

ROOT = Path(__file__).resolve().parents[1]
NAME = "tools/launcher_settings_schema.json"
SCHEMA = json.loads((ROOT / NAME).read_text(encoding="utf-8"))
STRING = r'"(?:[^"\\]|\\.)*"'
TYPES = {"bool": bool, "int": int, "enum": str, "string": str}


def source(name):
    return (ROOT / "tools" / name).read_text(encoding="utf-8")


def walk(text, start=0):
    """(index, character, bracket depth) outside string literals."""
    depth = 0
    for match in re.compile(STRING + r"|.", re.S).finditer(text, start):
        char = match.group()
        if len(char) > 1:
            continue
        depth += (char in "([{") - (char in ")]}")
        yield match.start(), char, depth


def block(text, pattern):
    """The first bracketed span at or after the end of pattern's match, brackets included."""
    match = re.search(pattern, text)
    assert match, f"not found: {pattern}"
    opened = None
    for at, char, depth in walk(text, match.end() - 1 if text[match.end() - 1] in "([{" else match.end()):
        if opened is None and char in "([{":
            opened = at
        if opened is not None and depth == 0:
            return text[opened:at + 1]
    raise AssertionError(f"unbalanced: {pattern}")


def split(text):
    """The top-level comma-separated parts inside text's outermost bracket."""
    start = next(at for at, char, _ in walk(text) if char in "([{")
    parts, last = [], start + 1
    for at, char, depth in walk(text, start):
        if (char == "," and depth == 1) or depth == 0:
            parts.append(text[last:at].strip())
            last = at + 1
        if depth == 0:
            break
    return [part for part in parts if part]


def strings(text):
    return [value[1:-1] for value in re.findall(STRING, text)]


def literal(token):
    token = token.strip()
    if token in ("true", "false"):
        return token == "true"
    if token.startswith('"'):
        return token[1:-1]
    return int(token) if re.fullmatch(r"-?\d+", token) else token


def settings(platform):
    """The schema's entries a platform shows as a row with choices, in the file's order."""
    return {key: entry for key, entry in SCHEMA.items() if platform in entry["platforms"] and "choices" in entry}


def labels(entry):
    return [choice["label"] for choice in entry["choices"]]


def values(key):
    return [choice["value"] for choice in SCHEMA[key]["choices"]]


def default_index(entry):
    # height has no fixed default: the launchers take the primary screen's.
    return None if entry["default"] is None else values_of(entry).index(entry["default"])


def values_of(entry):
    return [choice["value"] for choice in entry["choices"]]


def saved_keys(platform):
    keys = {key for key, entry in SCHEMA.items() if platform in entry["platforms"]}
    for entry in settings(platform).values():
        keys.update(other for choice in entry["choices"] for other in choice.get("also", {}))
    return keys


def fallbacks():
    """The value each saved key has when nothing saved it."""
    result = {key: entry["default"] for key, entry in SCHEMA.items() if entry["type"] != "string"}
    for entry in SCHEMA.values():
        for choice in entry.get("choices", []):
            if choice["value"] == entry["default"]:
                result.update(choice.get("also", {}))
    del result["height"]
    return result


def parse_windows():
    text = source("launcher.cs")
    arrays = {name: [literal(v) for v in split(block(text, rf"\[\] {name} = \{{"))]
              for name in ("Heights", "Samples", "Screens", "Sharpens", "Dumps", "DisplayModes", "FpsValues", "Games")}
    keyed = dict(re.findall(r'\{ "(\w+)", (\w+) \}', block(text, r"foreach \(var pair in new Dictionary<string, Row> \{")))
    rows = {}
    for key, var in keyed.items():
        code = block(text, rf"\b{var} = (?:new Row |Choice)(?=[({{])")
        if code.startswith("("):
            args = split(code) + [""] * 8
            fields = {"Label": args[0], "Info": args[1], "Names": args[2], "Default": args[4], "Section": args[6]}
        else:
            fields = dict(part.split(" = ", 1) for part in split(code))
        names = fields["Names"]
        rows[key] = {
            "label": literal(fields["Label"]), "description": literal(fields["Info"]),
            "section": strings(fields.get("Section", "")),
            "names": strings(names) if names.startswith("new[]") else None,
            "default": {"Samples.Length - 1": len(arrays["Samples"]) - 1, "Nearest(screenHeight)": None}.get(
                fields["Default"], fields["Default"] and literal(fields["Default"])),
        }
    pages = {}
    for chunk in block(text, r"pages = new\[\] \{").split("new Page {")[1:]:
        words = re.findall(r"\b\w+\b", re.sub(STRING, "", chunk.split("Rows = ", 1)[1]))
        by_var = {var: key for key, var in keyed.items()}
        pages[strings(chunk)[0]] = [by_var[word] for word in words if word in by_var]
    hidden = re.findall(r"r == (\w+)", block(text, r"bool IsRowVisibleForTitle\(Row r\)\s*\{"))
    by_var = {var: key for key, var in keyed.items()}
    return {
        "rows": rows, "pages": pages, "hidden": {by_var[var] for var in hidden if var in by_var},
        "saved": set(re.findall(r'merged\["(\w+)"\] =', text)),
        "fallbacks": re.findall(r'\b(?:Bool|Int|Str)\(\w+, "(\w+)", ([^()]*?)\)', text),
        "arrays": {"height": arrays["Heights"], "msaa": arrays["Samples"], "screen": arrays["Screens"],
                   "sharpen": arrays["Sharpens"], "textureDump": arrays["Dumps"],
                   "displayMode": arrays["DisplayModes"], "fps": arrays["FpsValues"], "game": arrays["Games"]},
        "text": text,
    }


def parse_macos():
    text = source("launcher_macos.swift")
    arrays = {name: [literal(v) for v in split(block(text, rf"\blet {name} = \["))]
              for name in ("heights", "samples", "screens", "sharpens", "dumps", "displayModes", "fpsValues", "games")}
    keyed = dict(re.findall(r'"(\w+)": (\w+)', block(text, r"let schemaRows: \[String: Row\] = \[")))
    rows = {}
    for key, var in keyed.items():
        args = split(block(text, rf"\blet {var} = Row\("))
        extra = dict(re.match(r"(\w+): (.*)", part, re.S).groups() for part in args if re.match(r"\w+: ", part))
        default = extra.get("defaultIndex", "0")
        rows[key] = {
            "label": literal(args[0]), "description": literal(args[1]), "section": strings(extra.get("section", "")),
            "names": strings(args[2]) if args[2].startswith("[") else None,
            "default": {"samples.count - 1": len(arrays["samples"]) - 1, "LauncherView.defaultHeightIdx": None}.get(
                default, literal(default)),
        }
    by_var = {var: key for key, var in keyed.items()}
    pages = {}
    for chunk in block(text, r"lazy var pages: \[Page\] = \[").split("Page(name: ")[1:]:
        words = re.findall(r"\b\w+\b", block(chunk, r"rows: \["))
        pages[strings(chunk)[0]] = [by_var[word] for word in words if word in by_var]
    hidden = re.findall(r"\w+", block(text, r"lazy var doa2uOnlyRows: \[Row\] = \["))
    chosen = text[text.index("func chosen("):text.index("return chosen\n")]
    found = re.findall(r'(?:bool|int|string)Setting\("(\w+)", ([^()]*?)\)', text)
    found += re.findall(r'saved\["(\w+)"\][^\n]*?\?\? (\w+)', text)
    if 'volume == "quiet" ? 1 : volume == "loud" ? 3 : 2' in text:
        found.append(("hitVoiceVolume", '"normal"'))
    return {
        "rows": rows, "pages": pages, "hidden": {by_var[var] for var in hidden if var in by_var},
        "saved": set(re.findall(r'"(\w+)": ', chosen)) | set(re.findall(r'chosen\["(\w+)"\] =', chosen)),
        "fallbacks": found,
        "arrays": {"height": arrays["heights"], "msaa": arrays["samples"], "screen": arrays["screens"],
                   "sharpen": arrays["sharpens"], "textureDump": arrays["dumps"],
                   "displayMode": arrays["displayModes"], "fps": arrays["fpsValues"], "game": arrays["games"]},
        "text": text,
    }


def parse_linux():
    text = source("launcher_sdl.cpp")
    arrays = {name: [literal(v) for v in split(block(text, rf"\b{name}\[\] = \{{"))]
              for name in ("kHeights", "kSamples", "kScreens", "kSharpens", "kDumps", "kDisplayModes", "kFpsValues",
                           "kGames", "kGameLabels", "kSharpenLabels", "kDumpLabels", "kDisplayLabels",
                           "kHitVoiceLabels", "kVoiceChatLabels", "kTextChatLabels", "kKeyboardPortLabels")}
    keyed = {key: item for item, key in re.findall(r'\{([A-Z_0-9]+), "(\w+)"\}',
                                                   block(text, r"kSchemaKeys\[\] = \{"))}
    by_item = {item: key for key, item in keyed.items()}
    items = re.findall(r"\w+", block(text, r"enum Item \{"))[:-1]
    table = dict(zip(items, split(block(text, r"Row kRows\[\] = \{"))))
    choice_text = block(text, r"static std::string choiceText\(int item, int value\)\s*\{")
    rows = {}
    for key, item in keyed.items():
        label, _, toggle, section, info = split(table[item])
        case = re.search(rf"case {item}: return ([^\n]*);", choice_text)
        names = ["Off", "On"]
        if case:
            expression = case.group(1)
            array = re.match(r"(k\w+Labels)\[", expression)
            if array:
                names = arrays[array.group(1)]
            elif expression.startswith("value ? "):
                names = strings(expression)[::-1]
            else:
                names = None  # formatted from the value arrays
        default = re.search(rf"launcher\.defaults\[{item}\] = ([^;]+);", text)
        default = default.group(1) if default else "0"
        rows[key] = {
            "label": literal(label), "description": literal(info), "section": strings(section), "names": names,
            "default": {"static_cast<int>(std::size(kSamples)) - 1": len(arrays["kSamples"]) - 1,
                        "nearestHeight(primary_h)": None}.get(default, literal(default)),
        }
    pages = {}
    for part in split(block(text, r"const Page kPages\[\] = \{")):
        fields = split(part)
        pages[literal(fields[0])] = [by_item[item] for item in re.findall(r"\w+", fields[3]) if item in by_item]
    hidden = re.findall(r"case (\w+):", block(text, r"bool isItemVisible\(int item\) const\s*\{"))
    return {
        "rows": rows, "pages": pages, "hidden": {by_item[item] for item in hidden if item in by_item},
        "saved": set(re.findall(r'\bput\("(\w+)"', text)),
        "fallbacks": re.findall(r'\bentry(?:Bool|Int|Str)\(entries, "(\w+)", ([^()]*?)\)', text),
        "arrays": {"height": arrays["kHeights"], "msaa": arrays["kSamples"], "screen": arrays["kScreens"],
                   "sharpen": arrays["kSharpens"], "textureDump": arrays["kDumps"],
                   "displayMode": arrays["kDisplayModes"], "fps": arrays["kFpsValues"], "game": arrays["kGames"]},
        "text": text,
    }


PARSERS = {"windows": parse_windows, "macos": parse_macos, "linux": parse_linux}


class SchemaTest(unittest.TestCase):
    def test_schema_is_well_formed(self):
        text = (ROOT / NAME).read_text(encoding="utf-8")
        self.assertTrue(text.isascii())
        self.assertNotRegex(text, r'\\[^"\\]')  # the SDL launcher decodes no other escapes
        for key, entry in SCHEMA.items():
            with self.subTest(key):
                self.assertEqual(set(entry) - {"section", "choices"},
                                 {"page", "label", "description", "type", "default", "platforms", "doa1u"})
                self.assertIn(entry["page"], ("Game", "Video", "Audio", "Gameplay", "Updates"))
                self.assertTrue(entry["platforms"])
                self.assertLessEqual(set(entry["platforms"]), set(PLATFORM_FILES))
                self.assertIs(type(entry["doa1u"]), bool)
                expected = TYPES[entry["type"]]
                if entry["default"] is not None:
                    self.assertIs(type(entry["default"]), expected)
                if "choices" not in entry:
                    self.assertEqual(entry["type"], "string")
                    continue
                for value in values_of(entry):
                    self.assertIn(type(value), (expected, type(None)))
                self.assertEqual(len(set(labels(entry))), len(entry["choices"]))
                if entry["default"] is not None:
                    self.assertIn(entry["default"], values_of(entry))
        self.assertEqual(labels(SCHEMA["height"]), [f"{v}p" for v in values("height")])
        self.assertEqual(labels(SCHEMA["fps"]), [f"{v} fps" for v in values("fps")])
        self.assertEqual(labels(SCHEMA["msaa"]), ["Off" if v == 1 else f"{v}x" for v in values("msaa")])
        self.assertEqual(labels(SCHEMA["screen"]), values("screen"))

    def test_every_release_ships_the_schema(self):
        for platform in PLATFORM_FILES:
            self.assertTrue(shipped(NAME, platform), platform)

    def test_launchers_agree_with_the_schema(self):
        for platform, parse in PARSERS.items():
            found = parse()
            shown = settings(platform)
            with self.subTest(platform, check="rows"):
                self.assertEqual(set(found["rows"]), set(shown))
            for key, entry in shown.items():
                with self.subTest(platform, key=key):
                    row = found["rows"][key]
                    self.assertEqual(row["label"], entry["label"])
                    self.assertEqual(row["description"], entry["description"])
                    self.assertEqual(row["section"], [entry["section"]] if "section" in entry else [])
                    self.assertEqual(row["default"], default_index(entry))
                    if row["names"] is not None:
                        self.assertEqual(row["names"], labels(entry))
                    if key in found["arrays"]:
                        self.assertEqual(found["arrays"][key], values(key))
                    else:
                        for value in values_of(entry):
                            if isinstance(value, str):
                                self.assertIn(f'"{value}"', found["text"])
            with self.subTest(platform, check="page order"):
                for page in {entry["page"] for entry in shown.values()}:
                    self.assertEqual(found["pages"][page], [k for k, e in shown.items() if e["page"] == page], page)
            with self.subTest(platform, check="hidden under DOA1U"):
                self.assertEqual(found["hidden"], {key for key, entry in shown.items() if not entry["doa1u"]})
            with self.subTest(platform, check="saved keys"):
                self.assertEqual(found["saved"], saved_keys(platform))

    def test_launchers_read_missing_keys_as_the_schema_default(self):
        expected = {key: value for key, value in fallbacks().items() if value is not None}
        for platform, parse in PARSERS.items():
            found = parse()
            read = {}
            for key, token in found["fallbacks"]:
                read.setdefault(key, set()).add(literal(token))
            for key, value in expected.items():
                if key not in saved_keys(platform):
                    continue
                with self.subTest(platform, key=key):
                    if key == "screen":  # derived from the older widescreen flag
                        self.assertIn('"widescreen", true) ? "16:9" : "4:3"', found["text"].replace(
                            'boolSetting("widescreen", true)', '"widescreen", true)'))
                    elif key == "hitVoices":  # an import's check also asks whether it was turned on
                        self.assertIn(value, read.get(key, ()))
                    else:
                        self.assertEqual(read.get(key), {value})

    def test_sdl_settings_start_at_the_schema_defaults(self):
        text = source("launcher_sdl.cpp")
        struct = block(text, r"struct Settings \{")
        loaded = re.findall(r'settings\.(\w+) = entry(?:Bool|Int|Str)\(entries, "(\w+)", [^()]*?\);', text)
        self.assertGreater(len(loaded), 15)
        for field, key in loaded:
            if key in ("height", "game_source"):
                continue
            with self.subTest(key):
                initial = re.search(rf"\b{field} = ([^;]+);", struct)
                self.assertEqual(literal(initial.group(1)), fallbacks()[key])

    def test_run_game_agrees_with_the_schema(self):
        text = source("run_game.py")
        read = set(re.findall(r'_launcher_json\(\)\.get\("(\w+)"', text))
        reader = text[text.index("def saved_settings("):text.index("def doaxbv_disc(")]
        read |= set(re.findall(r'saved(?:\.get\(|\[)"(\w+)"', reader))
        read |= set(re.findall(r'\("(\w+)", "\w+"\)', block(reader, r"for key, option in \(")))
        self.assertLessEqual(read, saved_keys("windows"))
        with tempfile.TemporaryDirectory() as folder, patch("run_game.ROOT", Path(folder)):
            (Path(folder) / "private").mkdir()
            self.assertIs(run_game.swimsuits_enabled(), SCHEMA["swimsuits"]["default"])
            options = {"height": "resolution", "textureDump": "dump_textures", "ambientOcclusion": "ao",
                       "skipIntro": "skip_intro", "unlockAll": "unlock_all", "freeCamera": "free_camera",
                       "randomCpuCostumes": "random_cpu_costumes", "uiUpscale": "ui_upscale",
                       "menuCategories": "menu_categories"}
            # run_game.py passes these on; the runner reads the rest of launcher.json itself.
            for key in ("game", "height", "msaa", "sharpen", "lighting", "fps", "textureDump", "ambientOcclusion",
                        "smaa", "vrr", "skipIntro", "surround", "unlockAll", "vulkan", "freeCamera",
                        "randomCpuCostumes", "uiUpscale", "menuCategories"):
                for value in values(key):
                    with self.subTest(key, value=value):
                        (Path(folder) / "private/launcher.json").write_text(json.dumps({key: value}))
                        expected = {} if (key, value) == ("textureDump", "off") else {options.get(key, key): value}
                        self.assertEqual(run_game.saved_settings(), expected)
        flags = {"--resolution": "height", "--msaa": "msaa", "--sharpen": "sharpen", "--lighting": "lighting",
                 "--fps": "fps", "--game": "game", "--dump-textures": "textureDump"}
        for flag, key in flags.items():
            with self.subTest(flag):
                choices = ast.literal_eval(re.search(rf'"{flag}"[^\n]*?choices=(\([^)]*\))', text).group(1))
                self.assertEqual(list(choices), [v for v in values(key) if (key, v) != ("textureDump", "off")])
        self.assertRegex(text, rf'unlock_all={SCHEMA["unlockAll"]["default"]},')
        self.assertRegex(text, rf'skip_intro={SCHEMA["skipIntro"]["default"]},')

    @unittest.skipUnless(os.name == "nt", "The launchers are Windows executables")
    def test_windows_launcher_loads_the_schema_but_keeps_saved_choices(self):
        script = r'''
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Web.Extensions
$asm = [Reflection.Assembly]::LoadFile($env:RECOMP_LAUNCHER_TEST_EXE)
$asm.GetType('Game').GetField('Root', [Reflection.BindingFlags]'Public, Static').SetValue($null, $env:RECOMP_LAUNCHER_TEST_ROOT)
$type = $asm.GetType('LauncherForm')
$form = $type.GetConstructor([type[]]@([string])).Invoke(@($null))
foreach ($name in 'smaa', 'ao') {
    $row = $type.GetField($name, [Reflection.BindingFlags]'NonPublic, Instance').GetValue($form)
    "$($row.Label)|$($row.Index)|$($row.Default)"
}
'''
        changed = json.loads(json.dumps(SCHEMA))
        for key, default in (("smaa", False), ("ambientOcclusion", True)):
            changed[key].update(label="From schema", default=default)
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            build_launchers(root)
            (root / "private").mkdir()
            (root / "tools").mkdir()
            (root / NAME).write_text(json.dumps(changed), encoding="utf-8")
            (root / "private/launcher.json").write_text(json.dumps({"ambientOcclusion": False}))
            env = dict(os.environ, RECOMP_LAUNCHER_TEST_EXE=str(root / "Launcher.exe"),
                       RECOMP_LAUNCHER_TEST_ROOT=str(root))
            result = subprocess.run(["powershell.exe", "-NoProfile", "-NonInteractive", "-STA",
                                     "-ExecutionPolicy", "Bypass", "-Command", script],
                                    env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertEqual(result.stdout.split("\n")[:2], ["From schema|0|0", "From schema|0|1"])


if __name__ == "__main__":
    unittest.main()
