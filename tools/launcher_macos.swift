// SPDX-License-Identifier: GPL-3.0-or-later
// macOS launcher: build the game from your Disc 2 ISO and pick resolution, display mode,
// anti-aliasing, sharpening, ambient occlusion, lighting, widescreen, VRR, 5.1 surround,
// DOA4 hit voices, the free camera, the intro skip, unlocks, costumes, the staff-roll dedication
// card, texture dumping and keyboard bindings, plus Jukebox imports; remember them in
// private/launcher.json, then exit 0 so launcher.sh starts the game. Mirrors tools/launcher.cs,
// with MSAA up to SDL_GPU's 8x. Adapted from committed DOA3 tools/launcher_macos.swift at ce393e4.
// Keyboard, mouse and GameController pads all work. Exits 1 if the window is closed.
import AppKit
import GameController
import UniformTypeIdentifiers

let root = URL(fileURLWithPath: CommandLine.arguments.count > 1
    ? CommandLine.arguments[1] : FileManager.default.currentDirectoryPath)
let settingsURL = root.appendingPathComponent("private/launcher.json")
let keyboardURL = root.appendingPathComponent("private/keyboard.json")
let updaterAvailable = FileManager.default.fileExists(atPath: root.appendingPathComponent("VERSION").path)

let heights = [480, 720, 1080, 1440, 2160]
let samples = [1, 2, 4, 8]
let screens = ["4:3", "16:9", "16:10", "21:9", "32:9"]
let sharpens = ["off", "low", "medium", "high"]
let toneMaps = ["off", "neutral", "filmic"]
let dumps = ["off", "png", "dds"]
let displayModes = ["windowed", "borderless", "fullscreen"]
let fpsValues = [60, 120, 180, 240]
let games = ["doa2u", "doa1u"]
// launcher.json's voiceChat and textChat, as recomp-runtime/pc_settings_store.cpp reads them.
let voiceChats = ["muted", "on", "off"]
let textChats = ["left", "stretch", "float", "off"]
// DOA1U has no PC SETTINGS page, so only DOA2U shows these.
let playHint = "Frame Data, Hold Feedback, Life Bar, Input Delay, Netplay Stats, KO Replay and more: in-game SETTINGS > PC SETTINGS"
let gameplayHint = "Training, HUD and online options are in-game: SETTINGS > PC SETTINGS"
let doaxbvPathURL = root.appendingPathComponent("private/doaxbv-path.txt")

// Merge into the current file on save. The game can update it while the launcher is open.
func readSettings() -> [String: Any]? {
    guard FileManager.default.fileExists(atPath: settingsURL.path) else { return [:] }
    guard let data = try? Data(contentsOf: settingsURL),
          let text = String(data: data, encoding: .utf8) else { return nil }
    if text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty { return [:] }
    return (try? JSONSerialization.jsonObject(with: data)) as? [String: Any]
}

var settings = readSettings() ?? [:]
// The GAME page builds from the player's own Disc 2 ISO, remembered in the shared game_source setting.
var gameSource: String = settings["game_source"] as? String ?? ""
let buildLogURL = root.appendingPathComponent("private/build.log")
func isDoa1uMissingOnDisc() -> Bool {
    let fm = FileManager.default
    let targetURL = root.appendingPathComponent("private/target.json")
    var dirs: [URL] = []
    var hasDisc = false
    if fm.fileExists(atPath: targetURL.path) {
        hasDisc = true
        if let data = try? Data(contentsOf: targetURL),
           let target = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] {
            if let doa1uPath = target["doa1u_xbe_path"] as? String, !doa1uPath.isEmpty,
               fm.fileExists(atPath: root.appendingPathComponent(doa1uPath).path) {
                return false
            }
            if let xbePath = target["xbe_path"] as? String, !xbePath.isEmpty {
                dirs.append(root.appendingPathComponent(xbePath).deletingLastPathComponent())
            }
        }
    }
    dirs.append(root.appendingPathComponent("private/play-disc"))
    dirs.append(root.appendingPathComponent("private/imported-disc/disc"))
    for dir in dirs {
        guard let entries = try? fm.contentsOfDirectory(atPath: dir.path) else { continue }
        for name in entries where name.lowercased().hasSuffix(".xbe") {
            hasDisc = true
            if name.lowercased() == "doa1.xbe" { return false }
        }
    }
    return hasDisc
}
func isBuilt(for game: String = "doa2u") -> Bool {
    if game == "doa1u" && isDoa1uMissingOnDisc() { return false }
    let runner = game == "doa1u" ? "build/recomp-program/recomp_doa1u_runner" : "build/recomp-program/recomp_program_runner"
    return FileManager.default.fileExists(atPath: root.appendingPathComponent(runner).path)
}
// The albums tools/import_soundtrack.py has put in jukebox/ for the game's Jukebox.
func jukeboxStatus() -> String {
    let albums = ["doa3", "doa4", "doaxbv", "doad"]
        .filter { FileManager.default.fileExists(atPath: root.appendingPathComponent("jukebox/\($0)/tracks.txt").path) }
        .map { $0 == "doaxbv" ? "DOAX" : $0.uppercased() }
    return albums.isEmpty
        ? "Import a DOA3, DOA4, DOAXBV, or Dimensions disc on the Game page to add its soundtrack"
        : "In the Jukebox: DOA2U, " + albums.joined(separator: ", ") + ". Import more discs on the Game page"
}

func importedDiscsSummary() -> String {
    let fm = FileManager.default
    var imported: [String] = []
    if fm.fileExists(atPath: root.appendingPathComponent("mods/doa1ps1-costumes/costumes/._doa1ps1_manifest.json").path) {
        imported.append("DOA1")
    }
    if fm.fileExists(atPath: root.appendingPathComponent("mods/doa2hc-costumes/costumes/._doa2hc_manifest.json").path) {
        imported.append("DOA2HC")
    }
    if fm.fileExists(atPath: root.appendingPathComponent("jukebox/doa3/tracks.txt").path)
        || fm.fileExists(atPath: root.appendingPathComponent("mods/.doa3-costumes.json").path)
        || fm.fileExists(atPath: root.appendingPathComponent("private/christie/christie.bin").path) {
        imported.append("DOA3")
    }
    if fm.fileExists(atPath: root.appendingPathComponent("jukebox/doa4/tracks.txt").path)
        || fm.fileExists(atPath: root.appendingPathComponent("private/doa4-voice-all/.import-complete").path)
        || fm.fileExists(atPath: root.appendingPathComponent("mods/.doa4-costumes.json").path) {
        imported.append("DOA4")
    }
    let hasDoaxbvPath = !((try? String(contentsOf: doaxbvPathURL, encoding: .utf8))?
        .components(separatedBy: .newlines).first?.trimmingCharacters(in: .whitespaces) ?? "").isEmpty
    if fm.fileExists(atPath: root.appendingPathComponent("jukebox/doaxbv/tracks.txt").path) || hasDoaxbvPath {
        imported.append("DOAX")
    }
    if fm.fileExists(atPath: root.appendingPathComponent("private/doax2-suits.pack").path) {
        imported.append("DOAX2")
    }
    if fm.fileExists(atPath: root.appendingPathComponent("jukebox/doad/tracks.txt").path) {
        imported.append("DOAD")
    }
    return imported.isEmpty ? "Optional discs" : imported.joined(separator: ", ")
}
func installedVersion() -> String? {
    let url = root.appendingPathComponent("VERSION")
    guard let text = try? String(contentsOf: url, encoding: .utf8) else { return nil }
    let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
    return trimmed.isEmpty ? nil : trimmed
}
// Matches rebuild_after_update() in tools/run_game.py: true when a release ZIP's VERSION
// differs from the selected game's receipt.json version.
func needsUpdateRebuild(for game: String = "doa2u") -> Bool {
    guard let version = installedVersion() else { return false }
    let receiptURL = root.appendingPathComponent(game == "doa1u" ? "private/program-doa1u/receipt.json" : "private/program/receipt.json")
    guard FileManager.default.fileExists(atPath: receiptURL.path) else { return false }
    guard let data = try? Data(contentsOf: receiptURL),
          let receipt = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] else { return true }
    return (receipt["version"] as? String) != version
}
func isIsoExtension(_ path: String) -> Bool {
    let ext = (path as NSString).pathExtension.lowercased()
    return ext == "iso" || ext == "xiso"
}

func isCardImageExtension(_ path: String) -> Bool {
    let ext = (path as NSString).pathExtension.lowercased()
    return ext == "cci" || ext == "3ds"
}

func isDiscArchiveFile(_ path: String) -> Bool {
    var isDir: ObjCBool = false
    guard FileManager.default.fileExists(atPath: path, isDirectory: &isDir), !isDir.boolValue else { return false }
    let name = (path as NSString).lastPathComponent.lowercased()
    return name == "bgm.afs" || name == "snd.afs" || name == "datahdd.afs" || name == "datadvd.afs" || name == "bgm.ssw"
}

func normalizeDiscPick(_ path: String) -> String {
    guard isDiscArchiveFile(path) else { return path }
    let parent = (path as NSString).deletingLastPathComponent
    if parent.isEmpty { return path }
    if (path as NSString).lastPathComponent.lowercased() == "bgm.ssw",
       (parent as NSString).lastPathComponent.lowercased() == "sound" {
        let romfs = (parent as NSString).deletingLastPathComponent
        return romfs.isEmpty ? parent : romfs
    }
    return parent
}

func intSetting(_ key: String, _ fallback: Int) -> Int {
    (settings[key] as? NSNumber)?.intValue ?? fallback
}
func boolSetting(_ key: String, _ fallback: Bool) -> Bool {
    (settings[key] as? NSNumber)?.boolValue ?? fallback
}
func stringSetting(_ key: String, _ fallback: String) -> String {
    settings[key] as? String ?? fallback
}
func decodeHitVoiceVolume(_ volume: String?, fallback: Int) -> Int {
    volume == "quiet" ? 1 : volume == "normal" ? 2 : volume == "loud" ? 3 : fallback
}
func hitVoicesIndex(_ saved: [String: Any]) -> Int {
    guard (saved["hitVoices"] as? NSNumber)?.boolValue ?? true else { return 0 }
    return decodeHitVoiceVolume(saved["hitVoiceVolume"] as? String, fallback: 2)
}
func screenSetting() -> String {
    settings["screen"] as? String ?? (boolSetting("widescreen", true) ? "16:9" : "4:3")
}
func ultrawideShape() -> String {
    guard let screen = NSScreen.screens.first else { return "64:27" }
    let w = Int(screen.frame.width * screen.backingScaleFactor)
    let h = Int(screen.frame.height * screen.backingScaleFactor)
    return w * 9 > h * 16 && w < h * 3 ? "\(w):\(h)" : "64:27"
}
let screenHeight: Int = {
    guard let screen = NSScreen.screens.first ?? NSScreen.main else { return 1080 }
    return Int(screen.frame.height * screen.backingScaleFactor)
}()

func wrapIndex(_ value: Int, _ count: Int) -> Int {
    guard count > 0 else { return 0 }
    return ((value % count) + count) % count
}

func rgb(_ r: Int, _ g: Int, _ b: Int, _ a: Int = 255) -> NSColor {
    NSColor(srgbRed: CGFloat(r) / 255, green: CGFloat(g) / 255, blue: CGFloat(b) / 255, alpha: CGFloat(a) / 255)
}
func font(_ name: String, _ size: CGFloat) -> NSFont { NSFont(name: name, size: size) ?? .boldSystemFont(ofSize: size) }

// tools/launcher_settings_schema.json, shared by the three launchers; empty when missing or unreadable.
let schema: [String: Any] = (try? Data(contentsOf: root.appendingPathComponent("tools/launcher_settings_schema.json")))
    .flatMap { (try? JSONSerialization.jsonObject(with: $0)) as? [String: Any] } ?? [:]

enum SchemaValue {
    case null, bool(Bool), int(Int), string(String)
    func matches(_ raw: Any?) -> Bool {
        guard let raw = raw else { return false }
        switch self {
        case .null:
            return raw is NSNull
        case .bool(let expected):
            guard let num = raw as? NSNumber, CFGetTypeID(num) == CFBooleanGetTypeID() else { return false }
            return num.boolValue == expected
        case .int(let expected):
            guard let num = raw as? NSNumber,
                  CFGetTypeID(num) != CFBooleanGetTypeID(),
                  !CFNumberIsFloatType(num) else { return false }
            return num.intValue == expected
        case .string(let expected):
            return (raw as? String) == expected
        }
    }
}

func expectedSchemaChoices(_ key: String) -> [(SchemaValue, [String: SchemaValue])]? {
    switch key {
    case "game": return games.map { (.string($0), [:]) }
    case "height": return heights.map { (.int($0), [:]) }
    case "displayMode": return displayModes.map { (.string($0), [:]) }
    case "screen": return screens.enumerated().map { (.string($0.element), ["widescreen": .bool($0.offset != 0)]) }
    case "fps": return fpsValues.map { (.int($0), [:]) }
    case "msaa": return samples.map { (.int($0), [:]) }
    case "sharpen": return sharpens.map { (.string($0), [:]) }
    case "lighting": return [(.string("original"), [:]), (.string("per-pixel"), [:])]
    case "toneMapping": return toneMaps.map { (.string($0), [:]) }
    case "hitVoiceVolume": return [(.null, ["hitVoices": .bool(false)]), (.string("quiet"), ["hitVoices": .bool(true)]),
                                   (.string("normal"), ["hitVoices": .bool(true)]), (.string("loud"), ["hitVoices": .bool(true)])]
    case "randomCpuCostumes": return [(.bool(false), ["cpuDoa1Costumes": .bool(true)]), (.bool(true), ["cpuDoa1Costumes": .bool(true)]),
                                      (.bool(true), ["cpuDoa1Costumes": .bool(false)])]
    case "voiceChat": return voiceChats.map { (.string($0), [:]) }
    case "textChat": return textChats.map { (.string($0), [:]) }
    case "textureDump": return dumps.map { (.string($0), [:]) }
    case "keyboardPort": return (0...3).map { (.int($0), [:]) }
    case "menuCategories", "unlockAll", "dedicationCard":
        return [(.bool(true), [:]), (.bool(false), [:])]
    case "smaa", "ambientOcclusion", "uiUpscale", "vrr", "surround", "skipIntro",
         "addedCostumes", "christie", "classicStageSelect", "freeCamera", "swimsuits",
         "swimsuit_start_favorite", "checkUpdates":
        return [(.bool(false), [:]), (.bool(true), [:])]
    default: return nil
    }
}

func schemaChoicesMatch(_ expected: [(SchemaValue, [String: SchemaValue])], _ choices: [[String: Any]]) -> Bool {
    guard choices.count == expected.count else { return false }
    for (choice, spec) in zip(choices, expected) {
        guard spec.0.matches(choice["value"]) else { return false }
        if spec.1.isEmpty {
            if let rawAlso = choice["also"], !(rawAlso is NSNull) {
                guard let also = rawAlso as? [String: Any], also.isEmpty else { return false }
            }
        } else {
            guard let also = choice["also"] as? [String: Any], also.count == spec.1.count else { return false }
            for (alsoKey, alsoExpected) in spec.1 {
                guard alsoExpected.matches(also[alsoKey]) else { return false }
            }
        }
    }
    return true
}

// A setting with its choices, or an action row when action != nil.
final class Row {
    var label: String
    var info: String
    var names: [String]
    var index: Int
    var defaultIndex: Int
    var section: String?
    var isToggle: Bool
    var action: (() -> Void)?
    init(_ label: String, _ info: String, _ names: [String], _ index: Int, defaultIndex: Int = 0,
         isToggle: Bool = false, section: String? = nil) {
        self.label = label; self.info = info; self.names = names
        self.index = max(0, index); self.defaultIndex = max(0, defaultIndex)
        self.isToggle = isToggle; self.section = section
    }
    // Text and defaults from the shared schema; a missing or mismatched entry keeps the built-in ones.
    func applySchema(_ key: String) {
        guard let entry = schema[key] as? [String: Any] else { return }
        if action != nil {
            if entry["choices"] != nil { return }
            label = entry["label"] as? String ?? label
            section = entry["section"] as? String ?? section
            return
        }
        var validatedChoices: [[String: Any]]?
        var validatedSpec: [(SchemaValue, [String: SchemaValue])]?
        if let rawChoices = entry["choices"] {
            guard let choices = rawChoices as? [[String: Any]],
                  choices.count == names.count,
                  let expected = expectedSchemaChoices(key),
                  schemaChoicesMatch(expected, choices) else { return }
            validatedChoices = choices
            validatedSpec = expected
        }
        label = entry["label"] as? String ?? label
        info = entry["description"] as? String ?? info
        section = entry["section"] as? String ?? section
        guard let choices = validatedChoices, let expected = validatedSpec else { return }
        let builtIn = names
        names = choices.enumerated().map { idx, choice in
            if let text = choice["label"] as? String, !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                return text
            }
            return builtIn[idx]
        }
        guard let fallback = entry["default"], !(fallback is NSNull),
              let found = expected.firstIndex(where: { $0.0.matches(fallback) }) else { return }
        defaultIndex = found
        let keys = [key] + expected.flatMap { Array($0.1.keys) }
        if keys.allSatisfy({ settings[$0] == nil }) { index = found }
    }
}

struct Page { let name: String; var info: String; let rows: [Row]; let hasDefaults: Bool }

struct OptionalDiscPlan {
    let id: String
    let title: String
    let summary: String
    let imported: Bool
    var found: String?
}

func runPythonHelper(_ scriptRel: String, _ args: [String], onStart: ((Process) -> Void)? = nil, done: @escaping (Int32, String) -> Void) {
    let process = Process()
    let output = Pipe()
    let script = root.appendingPathComponent(scriptRel).path
    let venv = root.appendingPathComponent("private/venv/bin/python3").path
    if FileManager.default.isExecutableFile(atPath: venv) {
        process.executableURL = URL(fileURLWithPath: venv)
        process.arguments = [script] + args
    } else {
        process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
        process.arguments = ["python3", script] + args
    }
    process.standardOutput = output
    process.standardError = output
    process.terminationHandler = { finished in
        let text = String(data: output.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
        let status = finished.terminationStatus
        DispatchQueue.main.async { done(status, text) }
    }
    do {
        try process.run()
        onStart?(process)
    } catch { DispatchQueue.main.async { done(1, "Cannot run python3: \(error.localizedDescription)") } }
}

func checkOptionalDiscSync(_ discId: String, _ path: String) -> String? {
    let process = Process()
    let output = Pipe()
    let script = root.appendingPathComponent("tools/optional_discs.py").path
    let venv = root.appendingPathComponent("private/venv/bin/python3").path
    if FileManager.default.isExecutableFile(atPath: venv) {
        process.executableURL = URL(fileURLWithPath: venv)
        process.arguments = [script, "--check", discId, path]
    } else {
        process.executableURL = URL(fileURLWithPath: "/usr/bin/env")
        process.arguments = ["python3", script, "--check", discId, path]
    }
    process.standardOutput = output
    process.standardError = output
    do {
        try process.run()
        process.waitUntilExit()
    } catch {
        return "Cannot run python3: \(error.localizedDescription)"
    }
    if process.terminationStatus == 0 { return nil }
    let text = String(data: output.fileHandleForReading.readDataToEndOfFile(), encoding: .utf8) ?? ""
    return text.split(whereSeparator: \.isNewline).last.map { String($0).trimmingCharacters(in: .whitespaces) }
        ?? "Selected disc does not match the expected game."
}

func parseOptionalPlan(_ text: String) -> [OptionalDiscPlan]? {
    guard let data = text.data(using: .utf8),
          let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
          let list = obj["discs"] as? [[String: Any]] else { return nil }
    return list.compactMap { item in
        guard let id = item["id"] as? String else { return nil }
        return OptionalDiscPlan(
            id: id,
            title: item["title"] as? String ?? id.uppercased(),
            summary: item["summary"] as? String ?? "",
            imported: item["imported"] as? Bool ?? false,
            found: item["found"] as? String
        )
    }
}

// Runs tools/update.py (check or install) off the main thread; done gets whether it succeeded and its last output line.
func runUpdate(_ command: String, done: @escaping (Bool, String) -> Void) {
    runPythonHelper("tools/update.py", [command]) { status, text in
        let last = text.split(separator: "\n").last.map(String.init) ?? (status == 0 ? "" : "Update failed (exit \(status))")
        done(status == 0, last)
    }
}

final class LauncherView: NSView {
    static let w: CGFloat = 960, h: CGFloat = 540, topH: CGFloat = 38, railW: CGFloat = 208
    static let contentX: CGFloat = railW + 28, contentRight: CGFloat = w - 28, contentW: CGFloat = contentRight - contentX
    static let headerY: CGFloat = topH + 14, listTopY: CGFloat = topH + 62
    static let gameHeroH: CGFloat = 196, gameListTopY: CGFloat = topH + 14 + gameHeroH + 16
    static let footerY: CGFloat = h - 52, footerH: CGFloat = 52
    static let taskBarH: CGFloat = 30, taskBarY: CGFloat = footerY - taskBarH - 8
    static let rowH: CGFloat = 32, rowGap: CGFloat = 2, gameRowH: CGFloat = 42, sectionH: CGFloat = 22, sectionGap: CGFloat = 8
    static let gamePage = 0, videoPage = 1, audioPage = 2, gameplayPage = 3, jukeboxPage = 4, updatePage = 5
    static let discordUrl = "https://discord.gg/56TGGxZnE3"

    static let defaultHeightIdx = heights.lastIndex(where: { $0 <= screenHeight }) ?? 0

    let resolution = Row("Resolution", "Sets the render height; width follows the chosen aspect ratio",
                         heights.map { "\($0)p" }, heights.lastIndex(where: { $0 <= intSetting("height", screenHeight) }) ?? 0,
                         defaultIndex: LauncherView.defaultHeightIdx, section: "Display")
    let displayMode = Row("Display Mode", "Windowed, borderless fullscreen over the monitor, or exclusive fullscreen",
                          ["Windowed", "Borderless", "Fullscreen"],
                          displayModes.firstIndex(of: stringSetting("displayMode", "borderless")) ?? 1, defaultIndex: 1)
    let screen = Row("Aspect Ratio", "Widescreen widens the game's camera; 16:9 menus keep their original proportions", screens,
                     screens.firstIndex(of: screenSetting()) ?? 3, defaultIndex: 1)
    let fps = Row("Frame Rate", "120-240 fps interpolates smoothly; 60 keeps original pacing, netplay-safe",
                  fpsValues.map { "\($0) fps" }, fpsValues.firstIndex(of: intSetting("fps", 60)) ?? 0, defaultIndex: 0)
    let msaa = Row("MSAA", "Smooths polygon edges; falls back to the GPU's highest supported sample count",
                   samples.map { $0 == 1 ? "Off" : "\($0)x" }, samples.lastIndex(where: { $0 <= intSetting("msaa", 8) }) ?? 0,
                   defaultIndex: samples.count - 1, section: "Image Quality")
    let smaa = Row("SMAA", "Applies SMAA Ultra post-process anti-aliasing after MSAA", ["Off", "On"],
                   boolSetting("smaa", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let sharpen = Row("Sharpening", "Sharpens the picture with AMD FidelityFX CAS after anti-aliasing",
                      ["Off", "Low", "Medium", "High"], sharpens.firstIndex(of: stringSetting("sharpen", "off")) ?? 0, defaultIndex: 0)
    let ao = Row("Ambient Occlusion", "Darkens creases and contact areas; Off leaves the picture as originally rendered",
                 ["Off", "On"], boolSetting("ambientOcclusion", false) ? 1 : 0, defaultIndex: 0, isToggle: true)
    let lighting = Row("Lighting", "Per-pixel smooths fighter and stage lighting; Original is Xbox vertex lighting",
                       ["Original", "Per-pixel"], stringSetting("lighting", "original") == "per-pixel" ? 1 : 0, defaultIndex: 0)
    let toneMapping = Row("Tone Mapping", "HDR tone mapping on Vulkan, D3D 12 and Metal; Neutral keeps midtones, Filmic uses AgX",
                          ["Off", "Neutral", "Filmic"], toneMaps.firstIndex(of: stringSetting("toneMapping", "off")) ?? 0, defaultIndex: 0)
    let uiUpscale = Row("UI Upscaling", "Redraws menus, fonts and the HUD smoother with xBRZ; Off keeps the original art", ["Off", "On"],
                        boolSetting("uiUpscale", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let vrr = Row("VRR", "For G-SYNC and FreeSync displays; fixed-refresh displays will tear when enabled",
                  ["Off", "On"], boolSetting("vrr", false) ? 1 : 0, defaultIndex: 0, isToggle: true)
    let surround = Row("Output", "5.1 plays the game's native surround mix", ["Stereo", "5.1"],
                       boolSetting("surround", false) ? 1 : 0, defaultIndex: 0, section: "Sound")
    let hitVoices = Row("Hit Voices", "Imported DOA4 hit grunts and KO voices in offline fights (import your DOA4 disc on the Game page)",
                        ["Off", "Quiet", "Normal", "Loud"], hitVoicesIndex(settings), defaultIndex: 2,
                        section: "DOA4 Hit Voices")
    let voiceChat = Row("Voice Chat", "Muted starts your mic muted (F7 unmutes); Off disables voice chat and the microphone",
                        ["Muted", "On", "Off"], voiceChats.firstIndex(of: stringSetting("voiceChat", "muted")) ?? 0,
                        section: "Online Chat")
    let textChat = Row("Text Chat", "Where Live text chat shows: left corner, stretched or floating along the bottom, or off",
                       ["Left", "Stretch", "Float", "Off"], textChats.firstIndex(of: stringSetting("textChat", "left")) ?? 0)
    let musicFolder = Row("Music Folder", "Open the user_music folder for your own MP3, WAV and FLAC songs; they appear in the Jukebox as USER",
                          ["Open"], 0, section: "Custom Music")
    let intro = Row("Intro Movies", "Skip jumps straight to the title screen at boot", ["Play", "Skip"],
                    boolSetting("skipIntro", false) ? 1 : 0, defaultIndex: 0, section: "Experience")
    let mainMenu = Row("Main Menu", "Grouped puts modes such as Sparring and Time Attack in categories; Original lists every mode in one row",
                       ["Grouped", "Original"], boolSetting("menuCategories", true) ? 0 : 1, defaultIndex: 0)
    let playRow = Row("Start Game", "Saves your settings and launches the game (F5 or Cmd+Return from any page)", ["Launch"], 0)
    let gameRow = Row("Title", "Choose which Dead or Alive Ultimate game to launch", ["DOA2 Ultimate", "DOA1 Ultimate"],
                      stringSetting("game", "doa2u") == "doa1u" ? 1 : 0, defaultIndex: 0)
    let chooseGame = Row("Disc 2 ISO", "", ["Choose ISO"], 0)
    let importDiscRow = Row("Import Disc", "Choose or drop a DOA (PS1), DOA2 Hardcore (PS2), DOA3, DOA4, DOAXBV, DOAX2, or Dimensions disc to import its music and extras",
                            ["Choose Disc"], 0)
    let updateRow = Row("Release Check", updaterAvailable ? "Choose Check to look for a newer release"
                        : "Updates are for the release ZIP; this is a source checkout", ["Check"], 0, section: "Release Updates")
    let checkAtStart = Row("Check at Startup", "Looks for a newer release automatically when the launcher opens", ["Off", "On"],
                           boolSetting("checkUpdates", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let backupAccount = Row("Backup Account", "Saves your online account to a file you keep. Never share it: whoever has it can play as you",
                            ["Backup"], 0, section: "Support")
    let restoreAccount = Row("Restore Account", "Makes a backup file your online account again; the current one is kept as live-identity.bin.bak",
                             ["Restore"], 0)
    let bugReport = Row("Create Bug Report", "Makes a ZIP of settings and recent logs to attach to an issue; it holds no account, saves or game files",
                        ["Create"], 0)
    let unlock = Row("Unlocks", "Earn offers only profile-earned items; Everything never overwrites your save",
                     ["Everything", "Earn"], boolSetting("unlockAll", true) ? 0 : 1, defaultIndex: 0)
    let freeCamera = Row("Free Camera", "Press F1 or click the right stick to fly the camera and take screenshots", ["Off", "On"],
                         boolSetting("freeCamera", false) ? 1 : 0, defaultIndex: 0, isToggle: true, section: "Tools")
    let swimsuits = Row("Swimsuits", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite; built from your DOAXBV or DOAX2 disc",
                        ["Off", "On"], boolSetting("swimsuits", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let startFavorite = Row("Start In Favorite", "Each fighter starts in her first favorite swimsuit (L3 + X / B)",
                            ["Off", "On"], boolSetting("swimsuit_start_favorite", false) ? 1 : 0, defaultIndex: 0, isToggle: true)
    let cpuCostumes = Row("CPU Costumes", "Random dresses CPU opponents in any unlocked costume, and No DOA1 leaves out the DOA1 ones; offline only", ["Default", "Random", "No DOA1"],
                          !boolSetting("randomCpuCostumes", false) ? 0 : boolSetting("cpuDoa1Costumes", true) ? 1 : 2, defaultIndex: 0)
    let addedCostumes = Row("Added Costumes", "Off hides costumes imported from other DOA games and stops importing more; your own mods stay",
                            ["Off", "On"], boolSetting("addedCostumes", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let christie = Row("Christie", "Off takes Christie off the roster, gives Random its slot back and stops importing her",
                       ["Off", "On"], boolSetting("christie", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let dedication = Row("Dedication Card", "Tomonobu Itagaki memorial card before the Story Mode credits", ["Show", "Hide"],
                         boolSetting("dedicationCard", true) ? 0 : 1, defaultIndex: 0)
    let stageSelect = Row("Stage Select", "Wide Hero shows a large live preview and every stage; Original keeps the game's strip", ["Wide Hero", "Original"],
                          boolSetting("classicStageSelect", false) ? 1 : 0, defaultIndex: 0)
    let textureDump = Row("Texture Dump", "Writes each texture once to textures/dumps for editing; may stutter while writing",
                          ["Off", "PNG", "DDS"], dumps.firstIndex(of: stringSetting("textureDump", "off")) ?? 0, defaultIndex: 0)
    let keyboardPort = Row("Keyboard Player", "Which player port the keyboard controls when a controller is also plugged in",
                           ["P1", "P2", "P3", "P4"], { let port = intSetting("keyboardPort", 0); return (0...3).contains(port) ? port : 0 }(),
                           defaultIndex: 0, section: "Controls")
    let keyBindingsRow = Row("Key Bindings", "View and change the keyboard keys bound to each controller button",
                             ["Open Editor"], 0)

    lazy var pages: [Page] = [
        Page(name: "Game", info: "Starts the game, builds it from your Disc 2 ISO, or imports optional DOA discs",
             rows: [playRow, gameRow, chooseGame, importDiscRow], hasDefaults: false),
        Page(name: "Video", info: "Display, frame rate, anti-aliasing, post-processing, and aspect ratio settings",
             rows: [resolution, displayMode, screen, fps, msaa, smaa, sharpen, ao, lighting, toneMapping, uiUpscale, vrr], hasDefaults: true),
        Page(name: "Audio", info: "Surround output, DOA4 hit voice volume and online chat",
             rows: [surround, hitVoices, voiceChat, textChat], hasDefaults: true),
        Page(name: "Gameplay", info: gameplayHint,
             rows: [intro, mainMenu, unlock, cpuCostumes, addedCostumes, christie, dedication, stageSelect, freeCamera, swimsuits, startFavorite, textureDump, keyboardPort, keyBindingsRow], hasDefaults: true),
        Page(name: "Jukebox", info: jukeboxStatus(),
             rows: [musicFolder], hasDefaults: false),
        Page(name: "Updates", info: updaterAvailable ? "Checks GitHub for a newer release and installs it"
             : "Updates are for the release ZIP; this is a source checkout",
             rows: [updateRow, checkAtStart, backupAccount, restoreAccount, bugReport], hasDefaults: true),
    ]

    var tab = LauncherView.gamePage, row = isBuilt(for: stringSetting("game", "doa2u") == "doa1u" ? "doa1u" : "doa2u") ? 0 : 2, inPage = true
    var scrollPx: CGFloat = 0, maxScrollPx: CGFloat = 0
    var hoverTab = -1, hoverRow = -1, hoverSeg = -1
    var hoverCancel = false, hoverPlay = false, hoverReset = false, hoverDiscord = false
    var usingHandCursor = false
    var resetArmedPage = -1
    var resetArmedUntil = Date.distantPast
    var notice: String?
    var taskProgress: String?
    var cancelRect: NSRect = .zero
    var playRect: NSRect = .zero
    var resetRect: NSRect = .zero
    var discordRect: NSRect = .zero
    var rowRects: [NSRect] = []
    var segRects: [[NSRect]] = []

    enum TaskKind { case build, discImport }
    var buildProcess: Process?
    var taskKind: TaskKind = .build
    var optionalPlanProcess: Process?
    var optionalPlanToken = 0
    var buildTimer: Timer?
    var buildStart = Date()
    var stopDeadline = Date.distantPast
    var pending: String?
    var updating = false, installing = false, planningOptional = false, supportRunning = false
    var voiceReceiptBeforeBuild: String?
    var hitVoicesEditedDuringTask = false
    var savedVoiceChatIndex = 0, savedTextChatIndex = 0, savedCpuCostumesIndex = 0
    var voiceChatEdited = false, textChatEdited = false, cpuCostumesEdited = false
    let voiceReceiptURL = root.appendingPathComponent("private/doa4-voice-all/.import-complete")

    func readVoiceReceiptStamp() -> String? {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: voiceReceiptURL.path),
              let mtime = attrs[.modificationDate] as? Date,
              let text = try? String(contentsOf: voiceReceiptURL, encoding: .utf8) else { return nil }
        return "\(mtime.timeIntervalSince1970):\(text)"
    }
    var tabs: [NSRect] = []
    var discMissingDoa1u = stringSetting("game", "doa2u") == "doa1u" && isDoa1uMissingOnDisc()
    var built = isBuilt(for: stringSetting("game", "doa2u") == "doa1u" ? "doa1u" : "doa2u")
    var needsRebuild = isBuilt(for: stringSetting("game", "doa2u") == "doa1u" ? "doa1u" : "doa2u")
        && needsUpdateRebuild(for: stringSetting("game", "doa2u") == "doa1u" ? "doa1u" : "doa2u")
    var updateBuild = false
    var importedDiscsSummaryText = importedDiscsSummary()
    var onPlay: () -> Void = {}

    // Native GameController polling (active only while the app is focused).
    var padTimer: Timer?
    var padHeld: UInt32 = 0
    var padDirX = 0, padDirY = 0
    var padRepeat = Date.distantFuture
    var gamepadMode = false
    var playstationPad = false

    let background = ["private/launcher-background.png", "private/launcher-background.jpg", "tools/launcher-background.jpg"]
        .lazy.compactMap { NSImage(contentsOf: root.appendingPathComponent($0)) }.first

    let titleFont = NSFont.systemFont(ofSize: 20, weight: .bold)
    let sectionFont = NSFont.systemFont(ofSize: 11.5, weight: .semibold)
    let navFont = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
    let rowFont = NSFont.systemFont(ofSize: 13.5, weight: .regular)
    let rowBoldFont = NSFont.systemFont(ofSize: 13.5, weight: .semibold)
    let ctrlFont = NSFont.systemFont(ofSize: 12, weight: .semibold)
    let metaFont = NSFont.systemFont(ofSize: 12, weight: .regular)
    let ctaFont = NSFont.systemFont(ofSize: 14, weight: .bold)
    let smallFont = NSFont.systemFont(ofSize: 11, weight: .semibold)
    let ultimateFont = font("HelveticaNeue-BoldItalic", 17)
    let logoFont = font("Arial-Black", 24), bigFont = font("Arial-Black", 44)

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    override init(frame: NSRect) {
        super.init(frame: frame)
        importDiscRow.action = { [weak self] in self?.chooseImportDisc() }
        updateRow.action = { [weak self] in self?.update(quiet: false) }
        backupAccount.action = { [weak self] in self?.chooseAccountBackup() }
        restoreAccount.action = { [weak self] in self?.chooseAccountRestore() }
        bugReport.action = { [weak self] in
            self?.runSupport(["bug-report"]) { path in
                let report = URL(fileURLWithPath: path)
                NSWorkspace.shared.activateFileViewerSelecting([report])
                self?.notice = "Created \(report.lastPathComponent). Attach it to your issue"
            }
        }
        playRow.action = { [weak self] in self?.startGame() }
        chooseGame.action = { [weak self] in self?.chooseGameDisc() }
        keyBindingsRow.action = { [weak self] in self?.chooseKeyBindings() }
        musicFolder.action = { [weak self] in
            guard let self = self else { return }
            let folder = root.appendingPathComponent("user_music", isDirectory: true)
            try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            NSWorkspace.shared.open(folder)
        }
        let schemaRows: [String: Row] = [
            "game": gameRow, "game_source": chooseGame, "height": resolution, "displayMode": displayMode, "screen": screen, "fps": fps,
            "msaa": msaa, "smaa": smaa, "sharpen": sharpen, "ambientOcclusion": ao, "lighting": lighting, "toneMapping": toneMapping,
            "uiUpscale": uiUpscale, "vrr": vrr, "surround": surround, "hitVoiceVolume": hitVoices,
            "voiceChat": voiceChat, "textChat": textChat,
            "skipIntro": intro, "menuCategories": mainMenu, "unlockAll": unlock, "randomCpuCostumes": cpuCostumes,
            "addedCostumes": addedCostumes, "christie": christie,
            "dedicationCard": dedication, "classicStageSelect": stageSelect, "freeCamera": freeCamera,
            "swimsuits": swimsuits, "swimsuit_start_favorite": startFavorite, "textureDump": textureDump,
            "keyboardPort": keyboardPort, "checkUpdates": checkAtStart,
        ]
        for (key, schemaRow) in schemaRows { schemaRow.applySchema(key) }
        savedVoiceChatIndex = voiceChat.index
        savedTextChatIndex = textChat.index
        savedCpuCostumesIndex = cpuCostumes.index
        refreshGameState()
        row = built ? 0 : 2
        registerForDraggedTypes([.fileURL])
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self, userInfo: nil))
        padTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in self?.pollGamepads() }
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    var doa1uSelected: Bool { gameRow.index == 1 }
    var selectedGame: String { games[gameRow.index] }
    func isPageVisible(_ m: Int) -> Bool {
        !(doa1uSelected && m == LauncherView.jukeboxPage)
    }
    // Settings only DOA2U honours (runner.cpp) stay hidden while DOA1U is selected.
    lazy var doa2uOnlyRows: [Row] = [hitVoices, intro, mainMenu, unlock, cpuCostumes, addedCostumes, christie, dedication,
                                     stageSelect, freeCamera, swimsuits, startFavorite, textureDump, importDiscRow]
    func isRowVisible(_ r: Row) -> Bool {
        !doa1uSelected || !doa2uOnlyRows.contains { $0 === r }
    }
    func pageSubtitle(_ m: Int) -> String {
        if doa1uSelected && m == LauncherView.audioPage { return "Surround output and online chat" }
        if doa1uSelected && m == LauncherView.gameplayPage { return "Keyboard controls" }
        return pages[m].info
    }
    func refreshGameState() {
        let game = selectedGame
        discMissingDoa1u = game == "doa1u" && isDoa1uMissingOnDisc()
        built = isBuilt(for: game)
        needsRebuild = built && needsUpdateRebuild(for: game)
        window?.title = doa1uSelected ? "Dead or Alive 1 Ultimate" : "Dead or Alive 2 Ultimate"
        if !isPageVisible(tab) { tab = LauncherView.gamePage; row = 0; scrollPx = 0 }
        showGame()
        clampScroll()
    }
    var rows: [Row] { pages[tab].rows.filter { isRowVisible($0) } }
    var hasTaskBar: Bool { buildProcess != nil || installing || planningOptional || supportRunning }
    var canCancelTask: Bool { buildProcess != nil || planningOptional }
    var listStartY: CGFloat { tab == LauncherView.gamePage ? LauncherView.gameListTopY : LauncherView.listTopY }
    var listBottom: CGFloat { hasTaskBar ? LauncherView.taskBarY - 6 : LauncherView.footerY - 8 }
    var currentRowH: CGFloat { tab == LauncherView.gamePage ? LauncherView.gameRowH : LauncherView.rowH }

    func computeRowLayout() -> ([CGFloat], CGFloat) {
        var yTops: [CGFloat] = []
        yTops.reserveCapacity(rows.count)
        var y: CGFloat = 0
        let rh = currentRowH
        for (i, r) in rows.enumerated() {
            if r.section != nil {
                if i > 0 { y += LauncherView.sectionGap }
                y += LauncherView.sectionH
            }
            yTops.append(y)
            y += rh + LauncherView.rowGap
        }
        return (yTops, y)
    }

    func clampScroll() {
        guard !rows.isEmpty else { row = 0; scrollPx = 0; maxScrollPx = 0; return }
        row = min(max(row, 0), rows.count - 1)
        let (yTops, totalH) = computeRowLayout()
        let viewH = max(40, listBottom - listStartY)
        maxScrollPx = max(0, totalH - viewH)
        var rowTop = yTops[row]
        if rows[row].section != nil { rowTop = max(0, rowTop - LauncherView.sectionH) }
        let rowBot = yTops[row] + currentRowH
        if rowTop < scrollPx { scrollPx = rowTop }
        else if rowBot > scrollPx + viewH { scrollPx = rowBot - viewH }
        scrollPx = min(max(scrollPx, 0), maxScrollPx)
    }

    func chosen(over latest: [String: Any], forPlay: Bool) -> [String: Any] {
        var chosen: [String: Any] = [
            "game": selectedGame,
            "height": heights[resolution.index],
            "displayMode": displayModes[displayMode.index],
            "msaa": samples[msaa.index],
            "smaa": smaa.index == 1,
            "sharpen": sharpens[sharpen.index],
            "ambientOcclusion": ao.index == 1,
            "lighting": lighting.index == 1 ? "per-pixel" : "original",
            "toneMapping": toneMaps[toneMapping.index],
            "uiUpscale": uiUpscale.index == 1,
            "menuCategories": mainMenu.index == 0,
            "vrr": vrr.index == 1,
            "fps": fpsValues[fps.index],
            "skipIntro": intro.index == 1,
            "surround": surround.index == 1,
            "hitVoices": hitVoices.index != 0,
            "checkUpdates": checkAtStart.index == 1,
            "unlockAll": unlock.index == 0,
            "freeCamera": freeCamera.index == 1,
            "addedCostumes": addedCostumes.index == 1,
            "christie": christie.index == 1,
            "swimsuits": swimsuits.index == 1,
            "swimsuit_start_favorite": startFavorite.index == 1,
            "dedicationCard": dedication.index == 0,
            "classicStageSelect": stageSelect.index == 1,
            "textureDump": dumps[textureDump.index],
            "keyboardPort": keyboardPort.index,
        ]
        // Keep newer in-game chat settings unless this launcher row was edited or missing on disk.
        if voiceChatEdited || voiceChat.index != savedVoiceChatIndex || latest["voiceChat"] == nil {
            chosen["voiceChat"] = voiceChats[voiceChat.index]
        }
        if textChatEdited || textChat.index != savedTextChatIndex || latest["textChat"] == nil {
            chosen["textChat"] = textChats[textChat.index]
        }
        // Keep newer in-game CPU costume settings unless this launcher row was edited or missing on disk.
        if cpuCostumesEdited || cpuCostumes.index != savedCpuCostumesIndex ||
            latest["randomCpuCostumes"] == nil || latest["cpuDoa1Costumes"] == nil {
            chosen["randomCpuCostumes"] = cpuCostumes.index != 0
            chosen["cpuDoa1Costumes"] = cpuCostumes.index != 2
        }
        // Keep both aspect keys from the game unless the launcher row changed.
        let resize = forPlay && screen.index == 3 && (latest["screen"] as? String) == screenSetting()
        let firstSave = latest["screen"] == nil && latest["widescreen"] == nil
        if firstSave || screen.index != (screens.firstIndex(of: screenSetting()) ?? 3) || resize {
            chosen["widescreen"] = screen.index != 0
            chosen["screen"] = screen.index == 3 ? ultrawideShape() : screens[screen.index]
        }
        // Turning Hit Voices off preserves the previously chosen volume (matching pc_settings_store.cpp).
        if hitVoices.index != 0 {
            chosen["hitVoiceVolume"] = hitVoices.index == 1 ? "quiet" : hitVoices.index == 3 ? "loud" : "normal"
        }
        if !gameSource.isEmpty { chosen["game_source"] = gameSource }
        return chosen
    }

    // Returns the error, if any.
    func saveSettings() -> String? {
        guard var latest = readSettings() else { return "Cannot read private/launcher.json" }
        latest.merge(chosen(over: latest, forPlay: false)) { $1 }
        do {
            try FileManager.default.createDirectory(at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            let data = try JSONSerialization.data(withJSONObject: latest, options: [.prettyPrinted, .sortedKeys])
            try data.write(to: settingsURL, options: .atomic)
            if voiceChatEdited || voiceChat.index != savedVoiceChatIndex { savedVoiceChatIndex = voiceChat.index; voiceChatEdited = false }
            if textChatEdited || textChat.index != savedTextChatIndex { savedTextChatIndex = textChat.index; textChatEdited = false }
            if cpuCostumesEdited || cpuCostumes.index != savedCpuCostumesIndex { savedCpuCostumesIndex = cpuCostumes.index; cpuCostumesEdited = false }
            return nil
        } catch {
            return "Cannot save private/launcher.json: \(error.localizedDescription)"
        }
    }

    // Saves only Hit Voices Off over a fresh read, as an import may have turned it on; returns the error, if any.
    func saveHitVoicesOff() -> String? {
        guard var latest = readSettings() else { return "could not read private/launcher.json to save Hit Voices Off" }
        latest["hitVoices"] = false
        do {
            try FileManager.default.createDirectory(at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            let data = try JSONSerialization.data(withJSONObject: latest, options: [.prettyPrinted, .sortedKeys])
            try data.write(to: settingsURL, options: .atomic)
            return nil
        } catch {
            return "could not save Hit Voices Off: \(error.localizedDescription)"
        }
    }

    func chooseKeyBindings() {
        let dialog = KeyBindingsDialog()
        if dialog.run() {
            notice = "Key bindings saved to private/keyboard.json"
        }
        window?.makeFirstResponder(self)
        needsDisplay = true
    }

    func showGame() {
        chooseGame.info = gameSource.isEmpty ? "No Disc 2 chosen; choose its .iso/.xiso, or drop it here"
            : "Disc: " + (gameSource as NSString).lastPathComponent
        if updateBuild {
            pages[LauncherView.gamePage].info = "Rebuilding after update to \(installedVersion() ?? "the new version")..."
        } else if needsRebuild {
            pages[LauncherView.gamePage].info = "Updated to \(installedVersion() ?? "a new version"). Choose Start Game to rebuild"
        } else if discMissingDoa1u {
            pages[LauncherView.gamePage].info = "No Doa1.xbe found on the imported disc"
        } else if !built && doa1uSelected {
            pages[LauncherView.gamePage].info = "DOA1 Ultimate is not built yet: choose or drop your Disc 2 ISO"
        } else {
            pages[LauncherView.gamePage].info = "Starts the game, builds it from your Disc 2 ISO, or imports optional DOA discs"
        }
    }

    func clearTransient() {
        notice = nil
        if Date() >= resetArmedUntil { resetArmedPage = -1 }
    }

    func chooseGameDisc() {
        if hasTaskBar { notice = "Wait for the current task to finish"; return }
        if let path = chooseISO("Choose your Dead or Alive Ultimate Disc 2 image (.iso or .xiso)") { useGame(path) }
    }

    func chooseISO(_ message: String) -> String? {
        let panel = NSOpenPanel()
        panel.message = message
        panel.canChooseFiles = true
        panel.canChooseDirectories = false
        panel.allowsMultipleSelection = false
        if #available(macOS 11.0, *) {
            var types: [UTType] = []
            if let iso = UTType(filenameExtension: "iso") { types.append(iso) }
            if let xiso = UTType(filenameExtension: "xiso") { types.append(xiso) }
            if !types.isEmpty { panel.allowedContentTypes = types }
        } else {
            panel.allowedFileTypes = ["iso", "xiso"]
        }
        return panel.runModal() == .OK ? panel.url?.path : nil
    }

    func chooseAccountBackup() {
        let panel = NSSavePanel()
        panel.message = "Backup your online account. Never share this file"
        panel.nameFieldStringValue = "live-identity.bin"
        if panel.runModal() == .OK, let path = panel.url?.path { runSupport(["backup-identity", "--overwrite", path]) }
    }

    func chooseAccountRestore() {
        let panel = NSOpenPanel()
        panel.message = "Choose a backup of your online account (live-identity.bin)"
        panel.canChooseDirectories = false
        guard panel.runModal() == .OK, let path = panel.url?.path else { return }
        let alert = NSAlert()
        alert.messageText = "Replace the online account on this Mac with this backup?"
        alert.addButton(withTitle: "Restore")
        alert.addButton(withTitle: "Cancel")
        if alert.runModal() == .alertFirstButtonReturn { runSupport(["restore-identity", path]) }
    }

    // Runs a short tools/support_tools.py command and shows its last line, which success also gets.
    func runSupport(_ args: [String], success: ((String) -> Void)? = nil) {
        guard !hasTaskBar else { notice = "Wait for the current task to finish"; return }
        supportRunning = true
        needsDisplay = true
        runPythonHelper("tools/support_tools.py", args) { [weak self] status, text in
            guard let self = self else { return }
            self.supportRunning = false
            let last = text.split(whereSeparator: \.isNewline).last.map(String.init)
            self.notice = last ?? "support_tools.py failed (exit \(status))"
            if status == 0, let last = last { success?(last) }
            self.needsDisplay = true
        }
    }

    func chooseImportDisc() {
        guard !hasTaskBar else { notice = "Wait for the current task to finish"; return }
        let panel = NSOpenPanel()
        panel.message = "Choose a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc image or extracted folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let path = panel.url?.path else { return }
        detectAndImportDisc(normalizeDiscPick(path), fallbackToBuild: false)
    }

    func detectAndImportDisc(_ path: String, fallbackToBuild: Bool) {
        guard buildProcess == nil, !planningOptional, !supportRunning else { notice = "Wait for the current task to finish"; return }
        guard !installing else { notice = "Wait for the update to finish"; return }
        optionalPlanToken += 1
        let token = optionalPlanToken
        planningOptional = true
        taskProgress = "Checking disc: " + (path as NSString).lastPathComponent + "..."
        notice = nil
        needsDisplay = true
        runPythonHelper("tools/import_soundtrack.py", ["--detect", path], onStart: { [weak self] proc in
            guard let self = self else { return }
            if token == self.optionalPlanToken {
                self.optionalPlanProcess = proc
            } else if proc.isRunning {
                proc.terminate()
            }
        }) { [weak self] status, text in
            guard let self = self, token == self.optionalPlanToken else { return }
            self.optionalPlanProcess = nil
            self.planningOptional = false
            defer { self.needsDisplay = true }
            guard self.buildProcess == nil, !self.installing else { return }
            self.taskProgress = nil
            let name = (path as NSString).lastPathComponent
            let lastLine = text.split(whereSeparator: \.isNewline).last
                .map { String($0).trimmingCharacters(in: .whitespaces) } ?? ""
            // A failed check is not a Disc 2: only a disc detected as DOA2U rebuilds the game.
            guard status == 0 else {
                var message = "Cannot check \(name)"
                if !lastLine.isEmpty { message += ": " + lastLine }
                if fallbackToBuild { message += ". To build, choose Disc 2 ISO on the Game page" }
                self.notice = message
                return
            }
            switch lastLine {
            case "doa3", "doa4", "doaxbv", "doax2", "doad", "playstation":
                if self.doa1uSelected {
                    self.notice = "Soundtrack and costume imports are for DOA2 Ultimate; switch Title to DOA2 Ultimate first"
                } else {
                    self.startDiscImport(path)
                }
            case "doa2u" where fallbackToBuild:
                self.useGame(path)
            case "doa2u":
                var isDir: ObjCBool = false
                let isFolder = FileManager.default.fileExists(atPath: path, isDirectory: &isDir) && isDir.boolValue
                self.notice = isFolder
                    ? "That is a Disc 2 folder; choose your Disc 2 .iso or .xiso on the Game page to build."
                    : "That is your Disc 2 ISO; choose Disc 2 ISO above to build the game."
            default:
                if isCardImageExtension(path) {
                    self.notice = "Choose a decrypted Dead or Alive Dimensions .cci or .3ds image to import."
                } else if fallbackToBuild {
                    self.notice = "\(name) is not Disc 2 or a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc."
                } else {
                    self.notice = "Choose a Dead or Alive (PS1), 2: Hardcore (PS2), 3, 4, Xtreme Beach Volleyball, Xtreme 2, or Dimensions disc to import."
                }
            }
        }
    }

    func startDiscImport(_ path: String) {
        tab = LauncherView.gamePage
        inPage = true
        row = rows.firstIndex { $0 === importDiscRow } ?? 3
        clampScroll()
        let venv = root.appendingPathComponent("private/venv/bin/python3").path
        let python = FileManager.default.isExecutableFile(atPath: venv) ? venv : "python3"
        startTask("/usr/bin/env", [python, root.appendingPathComponent("tools/import_soundtrack.py").path, "--refresh", path],
                  kind: .discImport)
    }

    func useGame(_ path: String) {
        guard buildProcess == nil, !planningOptional, !supportRunning else { notice = "Wait for the current task to finish"; return }
        guard !installing else { notice = "Wait for the update to finish"; return }
        var isDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: path, isDirectory: &isDirectory), !isDirectory.boolValue,
              isIsoExtension(path) else {
            notice = "Choose your Disc 2 .iso or .xiso image"
            tab = LauncherView.gamePage
            inPage = true
            row = 2
            scrollPx = 0
            return
        }
        gameSource = path
        settings["game_source"] = path
        showGame()
        tab = LauncherView.gamePage
        inPage = true
        row = 2
        scrollPx = 0
        startBuild()
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation { .copy }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self],
                                                         options: [.urlReadingFileURLsOnly: true]) as? [URL]
        guard let url = urls?.first else { return false }
        let rawPath = url.path
        let normalized = normalizeDiscPick(rawPath)
        detectAndImportDisc(normalized, fallbackToBuild: normalized == rawPath)
        needsDisplay = true
        return true
    }

    func stopOptionalPlan() {
        optionalPlanToken += 1
        if let process = optionalPlanProcess {
            if process.isRunning { process.terminate() }
            optionalPlanProcess = nil
        }
        planningOptional = false
    }

    func cancelBuild() {
        if buildProcess == nil {
            guard planningOptional else { return }
            stopOptionalPlan()
            taskProgress = nil
            notice = "Build cancelled"
            needsDisplay = true
            return
        }
        stopBuild()
        buildTimer?.invalidate()
        buildTimer = nil
        buildProcess = nil
        taskProgress = nil
        stopDeadline = .distantPast
        let kind = taskKind
        taskKind = .build
        updateBuild = false
        if kind == .build { showGame() }
        notice = kind == .discImport ? "Disc import cancelled" : "Build cancelled"
        // The stopped task may already have saved Hit Voices On over the player's Off.
        if hitVoicesEditedDuringTask && hitVoices.index == 0, let error = saveHitVoicesOff() {
            notice = (notice ?? "") + ", but " + error
        }
        if kind == .discImport { syncSavedDiscSources() }
        pages[LauncherView.jukeboxPage].info = jukeboxStatus()
        importedDiscsSummaryText = importedDiscsSummary()
        needsDisplay = true
    }

    func syncSavedDiscSources() {
        guard let data = try? Data(contentsOf: settingsURL),
              let latest = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
        for key in ["doa3_source", "doa4_source", "doaxbv_source", "doax2_source", "doad_source"] {
            settings[key] = latest[key]
        }
    }

    func startBuild() {
        guard buildProcess == nil, !planningOptional, !supportRunning else { return }
        if installing { notice = "Wait for the update to finish"; return }
        if gameSource.isEmpty { notice = "Choose your Disc 2 ISO first"; return }
        // The plan and the build read Added Costumes and Christie.
        if let error = saveSettings() { notice = error; needsDisplay = true; return }
        let disc = gameSource
        optionalPlanToken += 1
        let token = optionalPlanToken
        planningOptional = true
        taskProgress = "Checking for optional game images..."
        notice = nil
        needsDisplay = true
        runPythonHelper("tools/optional_discs.py", ["--plan", "--json", "--iso", disc], onStart: { [weak self] proc in
            guard let self = self else { return }
            if token == self.optionalPlanToken {
                self.optionalPlanProcess = proc
            } else if proc.isRunning {
                proc.terminate()
            }
        }) { [weak self] status, text in
            guard let self = self, token == self.optionalPlanToken else { return }
            self.optionalPlanProcess = nil
            defer {
                if token == self.optionalPlanToken { self.planningOptional = false }
                if self.buildProcess == nil && !self.planningOptional && !self.installing { self.taskProgress = nil }
                self.needsDisplay = true
            }
            self.taskProgress = nil
            if self.buildProcess != nil || self.installing { return }
            var plan = status == 0 ? parseOptionalPlan(text) : nil
            if var items = plan {
                if !self.promptMissingOptionalDiscs(&items) {
                    self.notice = "Build cancelled"
                    return
                }
                plan = items
            }
            guard token == self.optionalPlanToken, self.buildProcess == nil, !self.installing else { return }
            self.launchBuild(disc: disc, plan: plan)
        }
    }

    func promptMissingOptionalDiscs(_ items: inout [OptionalDiscPlan]) -> Bool {
        var useAll = false
        for i in items.indices {
            if items[i].imported { continue }
            if let found = items[i].found {
                if useAll { continue }
                let alert = NSAlert()
                alert.messageText = "Found \(items[i].title) disc"
                alert.informativeText = "\(items[i].summary).\n\n\(found)\n\nUse it in this build, use every disc found, or skip it."
                alert.addButton(withTitle: "Use Disc")
                alert.addButton(withTitle: "Use All")
                alert.addButton(withTitle: "Skip")
                alert.addButton(withTitle: "Cancel")
                switch alert.runModal() {
                case .alertFirstButtonReturn: break
                case .alertSecondButtonReturn: useAll = true
                case .alertThirdButtonReturn: items[i].found = nil
                default: return false
                }
                continue
            }
            var lastError: String? = nil
            while true {
                let alert = NSAlert()
                alert.messageText = "Optional \(items[i].title) disc not found"
                var info = "\(items[i].summary).\n\nAdd your \(items[i].title) image or extracted folder to include it in this build, or continue without it."
                if let err = lastError { info = "\(err)\n\n" + info }
                alert.informativeText = info
                alert.addButton(withTitle: "Add Disc")
                alert.addButton(withTitle: "Continue")
                alert.addButton(withTitle: "Cancel")
                let choice = alert.runModal()
                if choice == .alertThirdButtonReturn { return false }
                if choice == .alertSecondButtonReturn { break }
                let panel = NSOpenPanel()
                panel.message = "Choose your \(items[i].title) image or extracted folder"
                panel.canChooseFiles = true
                panel.canChooseDirectories = true
                panel.allowsMultipleSelection = false
                if panel.runModal() != .OK { continue }
                guard let picked = panel.url?.path else { continue }
                if let err = checkOptionalDiscSync(items[i].id, picked) {
                    lastError = err
                    continue
                }
                items[i].found = picked
                break
            }
        }
        return true
    }

    func launchBuild(disc: String, plan: [OptionalDiscPlan]?) {
        var args = [root.appendingPathComponent("build_game.sh").path, disc, "--no-optional-discs"]
        if let items = plan {
            for item in items where !item.imported {
                if let path = item.found, !path.isEmpty {
                    args.append("--\(item.id)")
                    args.append(path)
                }
            }
        } else {
            args.append("--discs-not-asked")
        }
        updateBuild = false
        showGame()
        startTask("/bin/bash", args, kind: .build)
    }

    func startUpdateBuild() {
        guard buildProcess == nil, !planningOptional, !installing, !supportRunning else { return }
        updateBuild = true
        startTask("/bin/bash", [root.appendingPathComponent("build_game.sh").path, "--update"], kind: .build)
        if buildProcess == nil {
            updateBuild = false
        } else {
            notice = "Updated to \(installedVersion() ?? "a new version"): rebuilding the game..."
        }
        showGame()
        needsDisplay = true
    }

    func startTask(_ executable: String, _ args: [String], kind: TaskKind) {
        if let error = saveSettings() { notice = error; needsDisplay = true; return }
        let logURL = kind == .discImport ? root.appendingPathComponent("private/import.log") : buildLogURL
        let manager = FileManager.default
        try? manager.createDirectory(at: logURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        guard manager.createFile(atPath: logURL.path, contents: nil),
              let log = try? FileHandle(forWritingTo: logURL) else { notice = "Cannot write private/\(logURL.lastPathComponent)"; return }
        let process = Process()
        process.executableURL = URL(fileURLWithPath: executable)
        process.arguments = args
        process.currentDirectoryURL = root
        var environment = ProcessInfo.processInfo.environment
        environment["PYTHONUNBUFFERED"] = "1"
        environment["PYTHONIOENCODING"] = "utf-8"
        process.environment = environment
        process.standardOutput = log
        process.standardError = log
        process.standardInput = FileHandle.nullDevice
        process.terminationHandler = { [weak self] finished in
            let status = finished.terminationStatus, exited = finished.terminationReason == .exit
            DispatchQueue.main.async { self?.taskFinished(finished, status: status, exited: exited) }
        }
        do { try process.run() } catch {
            notice = (kind == .discImport ? "Cannot start import: " : "Cannot start the build: ") + error.localizedDescription
            return
        }
        taskKind = kind
        hitVoicesEditedDuringTask = false
        if kind == .build {
            voiceReceiptBeforeBuild = readVoiceReceiptStamp()
        }
        buildProcess = process
        stopDeadline = .distantPast
        buildStart = Date()
        if kind != .build {
            taskProgress = "Importing disc..."
            notice = nil
            needsDisplay = true
            return
        }
        let prefix = updateBuild ? "Rebuilding" : "Building"
        taskProgress = "\(prefix) 00:00  \u{00B7}  Starting..."
        notice = nil
        buildTimer = Timer.scheduledTimer(withTimeInterval: 0.5, repeats: true) { [weak self] _ in
            guard let self = self, self.buildProcess != nil else { return }
            let seconds = Int(Date().timeIntervalSince(self.buildStart))
            let tail = self.logTail()
            let label = self.updateBuild ? "Rebuilding" : "Building"
            self.taskProgress = String(format: "%@ %02d:%02d", label, seconds / 60, seconds % 60) + (tail.isEmpty ? "" : "  \u{00B7}  " + tail)
            self.needsDisplay = true
        }
    }

    func logTail(_ url: URL? = nil) -> String {
        guard let handle = try? FileHandle(forReadingFrom: url ?? buildLogURL) else { return "" }
        defer { try? handle.close() }
        let size = (try? handle.seekToEnd()) ?? 0
        try? handle.seek(toOffset: size > 4096 ? size - 4096 : 0)
        let data = (try? handle.readToEnd()) ?? Data()
        return String(decoding: data, as: UTF8.self).split(whereSeparator: \.isNewline).last
            .map { $0.trimmingCharacters(in: .whitespaces) } ?? ""
    }

    func taskFinished(_ process: Process, status: Int32, exited: Bool) {
        // A cancelled task can finish after another one has started.
        guard buildProcess === process else { return }
        buildTimer?.invalidate()
        buildTimer = nil
        buildProcess = nil
        taskProgress = nil
        let kind = taskKind
        taskKind = .build
        if kind == .discImport {
            syncSavedDiscSources()
            pages[LauncherView.jukeboxPage].info = jukeboxStatus()
            importedDiscsSummaryText = importedDiscsSummary()
            if exited && status == 0 {
                let logURL = root.appendingPathComponent("private/import.log")
                let logText = (try? String(contentsOf: logURL, encoding: .utf8)) ?? ""
                let lines = logText.split(whereSeparator: \.isNewline)
                    .map { String($0).trimmingCharacters(in: .whitespaces) }
                let voicesImported = logText.contains("DOA4 hit voices imported.")
                var voiceSaveNotice: String?
                if !hitVoicesEditedDuringTask && logText.contains("Kept the Hit Voices setting saved during the import.") {
                    // The game or another launcher saved it, so it is newer than this row.
                    if let latest = readSettings() { hitVoices.index = hitVoicesIndex(latest) }
                } else if voicesImported && hitVoices.index == 0 {
                    if !hitVoicesEditedDuringTask {
                        hitVoices.index = hitVoices.defaultIndex
                    } else if let error = saveHitVoicesOff() {
                        voiceSaveNotice = "Voices imported, but " + error
                    }
                }
                let doaxSuitsOnly = lines.last(where: { $0.hasPrefix("DOAXBV swimsuits disc set to ") })
                let doa3Status = lines.last(where: {
                    $0.hasPrefix("DOA3 soundtrack imported; restart the game") ||
                    $0.hasPrefix("DOA3 soundtrack imported; build the game")
                })
                let doa4Status = lines.last(where: {
                    $0.hasPrefix("DOA4 soundtrack imported; restart the game") ||
                    $0.hasPrefix("DOA4 soundtrack imported; build the game")
                })
                let christieRegionNote = lines.contains("Note: playable Christie requires a DOA3 Japan (3.1) or Europe (3.2) disc.")
                if let doaxSuitsOnly = doaxSuitsOnly {
                    notice = doaxSuitsOnly
                } else if let playstation = lines.last(where: { $0.hasSuffix("costumes imported. Open Character Select to wear them.") }) {
                    notice = playstation
                } else if logText.contains("Warning: DOA4 soundtrack and hit voices need FFmpeg") {
                    var failed: [String] = []
                    if lines.contains(where: { $0.contains("Warning: DOA4 costumes") }) { failed.append("costumes") }
                    if lines.contains(where: { $0.contains("Warning: DOA4 slope throws") }) { failed.append("slope throws") }
                    notice = failed.isEmpty
                        ? "DOA4 extras imported, but soundtrack and hit voices need FFmpeg; see private/import.log"
                        : "DOA4 " + failed.joined(separator: " and ") + " failed, and soundtrack/voices need FFmpeg; see private/import.log"
                } else if lines.contains(where: { $0.contains("Warning: DOA3") }) {
                    var failed: [String] = []
                    if lines.contains(where: { $0.contains("Warning: DOA3 Christie") || $0.contains("Warning: DOA3 costumes and Christie") }) { failed.append("Christie") }
                    if lines.contains(where: { $0.contains("Warning: DOA3 costumes") }) { failed.append("costumes") }
                    var message = failed.isEmpty
                        ? "Soundtrack imported, but a DOA3 extra failed; see private/import.log"
                        : "Soundtrack imported, but DOA3 " + failed.joined(separator: " and ") + " failed; see private/import.log"
                    if let doa3Status = doa3Status { message += ". " + doa3Status }
                    notice = message
                } else if logText.contains("Warning: DOAXBV disc path could not be saved") {
                    notice = "Soundtrack imported, but the DOAXBV swimsuit disc path could not be saved; see private/import.log"
                } else if logText.contains("DOAXBV soundtrack imported (music only)") {
                    notice = "DOAXBV soundtrack imported (music only); disc is missing readable swimsuit archives"
                } else if lines.contains(where: { $0.contains("Warning: DOA4") }) {
                    var failed: [String] = []
                    if lines.contains(where: { $0.contains("Warning: DOA4 hit voices") }) { failed.append("hit voices") }
                    if lines.contains(where: { $0.contains("Warning: DOA4 costumes") }) { failed.append("costumes") }
                    if lines.contains(where: { $0.contains("Warning: DOA4 slope throws") || $0.contains("Warning: DOA4 costumes and slope throws") }) { failed.append("slope throws") }
                    var message = failed.isEmpty
                        ? "Soundtrack imported, but a DOA4 extra failed; see private/import.log"
                        : "Soundtrack imported, but DOA4 " + failed.joined(separator: " and ") + " failed; see private/import.log"
                    if let doa4Status = doa4Status { message += ". " + doa4Status }
                    notice = message
                } else if logText.contains("DOA3 soundtrack, costumes, and playable Christie imported.") {
                    notice = "DOA3 imported with soundtrack, costumes, and playable Christie"
                } else if let doa3Status = doa3Status {
                    notice = christieRegionNote ? doa3Status + " (Christie needs DOA3 Japan 3.1/Europe 3.2)" : doa3Status
                } else if logText.contains("Playable Christie imported.") {
                    notice = "DOA3 soundtrack and playable Christie imported"
                } else if logText.contains("DOA3 soundtrack and costumes imported.") {
                    notice = christieRegionNote
                        ? "DOA3 soundtrack and costumes imported (Christie needs DOA3 Japan 3.1/Europe 3.2)"
                        : "DOA3 soundtrack and costumes imported. Open JUKEBOX or Character Select"
                } else if christieRegionNote {
                    notice = "DOA3 imported (Christie needs DOA3 Japan 3.1/Europe 3.2)"
                } else if let doa4Status = doa4Status {
                    notice = doa4Status
                } else {
                    var extras: [String] = []
                    if voicesImported || logText.contains("DOA4 hit voices refreshed.") { extras.append("hit voices") }
                    if logText.contains("DOA4 costumes imported.") { extras.append("costumes") }
                    if logText.contains("Christie DOA4 slope throws imported.") { extras.append("slope throws") }
                    notice = extras.isEmpty
                        ? "Disc imported. Open the Jukebox in-game to play it"
                        : "DOA4 soundtrack imported with " + extras.joined(separator: ", ")
                }
                if let voiceSaveNotice = voiceSaveNotice { notice = voiceSaveNotice }
            } else {
                let tail = logTail(root.appendingPathComponent("private/import.log"))
                notice = "Import failed" + (tail.isEmpty ? "" : ": " + tail) + " (see private/import.log)"
            }
            needsDisplay = true
            return
        }
        updateBuild = false
        let hadNeedsRebuild = needsRebuild
        refreshGameState()
        if !(exited && status == 0) {
            needsRebuild = built && (hadNeedsRebuild || needsUpdateRebuild(for: selectedGame))
        }
        pages[LauncherView.jukeboxPage].info = jukeboxStatus()
        importedDiscsSummaryText = importedDiscsSummary()
        showGame()
        var saveError: String?
        if exited && status == 0 {
            if let data = try? Data(contentsOf: settingsURL),
               let latest = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                for key in ["doa3_source", "doa4_source", "doaxbv_source", "doax2_source", "doad_source"] {
                    if let val = latest[key] { settings[key] = val }
                }
                let voiceReceiptAfter = readVoiceReceiptStamp()
                if let after = voiceReceiptAfter,
                    after != voiceReceiptBeforeBuild,
                    hitVoices.index == 0,
                    (latest["hitVoices"] as? Bool) == true {
                    if !hitVoicesEditedDuringTask {
                        hitVoices.index = decodeHitVoiceVolume(latest["hitVoiceVolume"] as? String, fallback: hitVoices.defaultIndex)
                    } else if let error = saveHitVoicesOff() {
                        saveError = error
                    }
                }
            }
            // A missing or failed DOA1U does not fail the build; build_game.py says so near the end of its output.
            let buildLogText = (try? String(contentsOf: buildLogURL, encoding: .utf8)) ?? ""
            let withoutDoa1u = buildLogText.contains("Built without DOA1 Ultimate")
            let christieSkipped = buildLogText.contains("Skipping playable Christie")
            let result = withoutDoa1u ? "Built without DOA1 Ultimate" : "Build complete"
            if let error = saveError {
                notice = result + "; " + error
            } else {
                notice = result + (christieSkipped ? ". Christie skipped (needs DOA3 Japan 3.1/Europe 3.2)"
                    : withoutDoa1u ? " (see private/build.log)"
                    : ". Choose Play (or press F5) to start")
            }
            if tab == LauncherView.gamePage { inPage = true; row = 0; scrollPx = 0 }
        } else {
            let tail = logTail()
            let base = tail.hasPrefix("Build failed") ? tail : "Build failed: " + tail
            notice = base + " (see private/build.log)"
            if tab == LauncherView.gamePage { inPage = true; row = 2; scrollPx = 0 }
        }
        needsDisplay = true
    }

    func stopBuild() {
        guard let process = buildProcess, process.isRunning else { return }
        let tree = Process()
        tree.executableURL = URL(fileURLWithPath: "/bin/sh")
        tree.arguments = ["-c", "kill_tree() { for c in $(pgrep -P $1); do kill_tree $c; done; kill -TERM $1; }; kill_tree $0",
                          String(process.processIdentifier)]
        try? tree.run()
        tree.waitUntilExit()
        process.waitUntilExit()
    }

    func exitBlocked() -> Bool {
        if waitForInstall() { return true }
        guard buildProcess != nil else { return false }
        if Date() < stopDeadline { stopBuild(); return false }
        stopDeadline = Date().addingTimeInterval(4)
        notice = taskKind == .discImport ? "Quit again or click Cancel to stop importing the disc"
            : "A build is running. Quit again (or click Cancel) to stop it"
        needsDisplay = true
        return true
    }

    func update(quiet: Bool) {
        if updating { return }
        if !updaterAvailable {
            if !quiet { notice = "Updates are for the release ZIP; this is a source checkout" }
            return
        }
        if planningOptional || supportRunning {
            if !quiet { notice = "Wait for the current task to finish" }
            return
        }
        if pending != nil && buildProcess != nil { notice = "Wait for the current task to finish"; return }
        installing = pending != nil
        updating = true
        updateRow.names = ["Working"]
        if installing { taskProgress = "Downloading update \(pending ?? "")..." }
        if !quiet { notice = installing ? "Downloading \(pending ?? "")" : "Checking for updates" }
        runUpdate(installing ? "install" : "check") { [weak self] ok, output in
            guard let self = self else { return }
            let installed = self.installing
            self.updating = false
            self.installing = false
            if self.buildProcess == nil && !self.planningOptional { self.taskProgress = nil }
            if ok && installed {
                self.pending = nil
                self.needsRebuild = self.built && (self.needsRebuild || needsUpdateRebuild(for: self.selectedGame))
                self.showGame()
                let msg = output.isEmpty ? "You have the latest version"
                    : "Updated to \(output). Reopen the launcher to rebuild the game"
                self.updateRow.info = msg
                self.notice = msg
            } else if ok {
                self.pending = output.isEmpty ? nil : output
                let msg = self.pending.map { "Version \($0) is available. Choose Install" } ?? "You have the latest version"
                self.updateRow.info = msg
                if !quiet { self.notice = msg }
            } else if !quiet {
                self.notice = output
            }
            self.updateRow.names = [self.pending == nil ? "Check" : "Install"]
            self.needsDisplay = true
        }
    }

    func resetCurrentPage() {
        guard pages[tab].hasDefaults else { return }
        let now = Date()
        if resetArmedPage == tab && now < resetArmedUntil {
            for r in rows where r.action == nil {
                r.index = r.defaultIndex
                if r === hitVoices && buildProcess != nil { hitVoicesEditedDuringTask = true }
                if r === voiceChat { voiceChatEdited = true }
                if r === textChat { textChatEdited = true }
                if r === cpuCostumes { cpuCostumesEdited = true }
            }
            resetArmedPage = -1
            notice = "Defaults restored on \(pages[tab].name)"
        } else {
            resetArmedPage = tab
            resetArmedUntil = now.addingTimeInterval(4)
            notice = "Click Confirm Reset? again to restore defaults on \(pages[tab].name)"
        }
    }

    @discardableResult
    func change(_ delta: Int) -> Bool {
        let r = rows[row]
        guard r.action == nil else { return false }
        r.index = wrapIndex(r.index + delta, r.names.count)
        if r === hitVoices && buildProcess != nil { hitVoicesEditedDuringTask = true }
        if r === voiceChat { voiceChatEdited = true }
        if r === textChat { textChatEdited = true }
        if r === cpuCostumes { cpuCostumesEdited = true }
        if r === gameRow { refreshGameState() }
        return true
    }

    func waitForInstall() -> Bool {
        guard installing else { return false }
        tab = LauncherView.updatePage
        inPage = true
        row = 0
        scrollPx = 0
        notice = "Wait for the update to finish"
        needsDisplay = true
        return true
    }

    func startGame() {
        if waitForInstall() { return }
        if buildProcess != nil || planningOptional || supportRunning {
            tab = LauncherView.gamePage; inPage = true; row = 2; scrollPx = 0
            notice = "Wait for the current task to finish"
            return
        }
        if discMissingDoa1u {
            tab = LauncherView.gamePage; inPage = true; row = 1; scrollPx = 0
            notice = "Dead or Alive 1 Ultimate is unavailable: no Doa1.xbe found on the imported disc"
            return
        }
        if !built {
            tab = LauncherView.gamePage; inPage = true; row = 2; scrollPx = 0
            notice = doa1uSelected ? "Dead or Alive 1 Ultimate is not built yet. Choose or drop your Disc 2 ISO to build it"
                : "Choose or drop your Disc 2 ISO to build the game"
            return
        }
        if needsRebuild || needsUpdateRebuild(for: selectedGame) {
            needsRebuild = true
            startUpdateBuild()
            return
        }
        onPlay()
    }

    func pressPrimaryCta() {
        if waitForInstall() { return }
        if buildProcess != nil || planningOptional || supportRunning { notice = "Wait for the current task to finish"; return }
        if built { startGame(); return }
        tab = LauncherView.gamePage; inPage = true; row = 2; scrollPx = 0
        chooseGameDisc()
    }

    func switchPage(_ delta: Int) {
        var next = tab
        for _ in 0..<pages.count {
            next = wrapIndex(next + delta, pages.count)
            if isPageVisible(next) { break }
        }
        tab = next
        row = 0
        scrollPx = 0
        hoverRow = -1
        hoverSeg = -1
        resetArmedPage = -1
    }

    func accept() {
        if !inPage {
            inPage = true
            row = 0
            clampScroll()
        } else if let action = rows[row].action {
            action()
        } else {
            change(1)
        }
    }

    func back(canClose: Bool) {
        if inPage { inPage = false }
        else if canClose { NSApp.terminate(nil) }
    }

    func pollGamepads() {
        var buttons: UInt32 = 0
        var ps = false
        for controller in GCController.controllers() {
            if controller.productCategory.lowercased().contains("dual") || controller.productCategory.lowercased().contains("playstation") {
                ps = true
            }
            guard let pad = controller.extendedGamepad else { continue }
            if pad.dpad.up.isPressed || pad.leftThumbstick.yAxis.value > 0.5 { buttons |= 0x1 }
            if pad.dpad.down.isPressed || pad.leftThumbstick.yAxis.value < -0.5 { buttons |= 0x2 }
            if pad.dpad.left.isPressed || pad.leftThumbstick.xAxis.value < -0.5 { buttons |= 0x4 }
            if pad.dpad.right.isPressed || pad.leftThumbstick.xAxis.value > 0.5 { buttons |= 0x8 }
            if pad.buttonMenu.isPressed { buttons |= 0x10 }
            if pad.leftShoulder.isPressed { buttons |= 0x100 }
            if pad.rightShoulder.isPressed { buttons |= 0x200 }
            if pad.buttonA.isPressed { buttons |= 0x1000 }
            if pad.buttonB.isPressed { buttons |= 0x2000 }
            if pad.buttonX.isPressed { buttons |= 0x4000 }
        }
        if ps != playstationPad { playstationPad = ps; if gamepadMode { needsDisplay = true } }
        guard NSApp.isActive else {
            padHeld = buttons
            padDirX = 0; padDirY = 0
            return
        }
        let pressed = buttons & ~padHeld
        padHeld = buttons

        var dirty = false
        func onPad() { gamepadMode = true; clearTransient(); dirty = true }
        if (pressed & 0x1000) != 0 { onPad(); accept() }
        if (pressed & 0x10) != 0 { onPad(); startGame() }
        if (pressed & 0x2000) != 0 { onPad(); back(canClose: true) }
        if (pressed & 0x4000) != 0 { onPad(); if canCancelTask { cancelBuild() } }
        if (pressed & 0x100) != 0 { onPad(); switchPage(-1) }
        if (pressed & 0x200) != 0 { onPad(); switchPage(1) }

        let dx = ((buttons & 0x8) != 0 ? 1 : 0) - ((buttons & 0x4) != 0 ? 1 : 0)
        var dy = ((buttons & 0x2) != 0 ? 1 : 0) - ((buttons & 0x1) != 0 ? 1 : 0)
        if dx != 0 { dy = 0 }
        let now = Date()
        if dx != padDirX || dy != padDirY {
            padDirX = dx; padDirY = dy
            padRepeat = now.addingTimeInterval(0.35)
            if dx != 0 || dy != 0 {
                onPad()
                applyDirection(dx, dy)
            }
        } else if (dx != 0 || dy != 0) && now >= padRepeat {
            padRepeat = now.addingTimeInterval(0.12)
            onPad()
            applyDirection(dx, dy)
        }
        if dirty { needsDisplay = true }
    }

    func applyDirection(_ dx: Int, _ dy: Int) {
        if !inPage {
            if dy != 0 { switchPage(dy) }
            else if dx > 0 { accept() }
        } else if dx != 0 {
            if !change(dx) && dx < 0 { inPage = false }
        } else if dy != 0 {
            row = wrapIndex(row + dy, rows.count)
            clampScroll()
        }
    }

    override func keyDown(with event: NSEvent) {
        gamepadMode = false
        clearTransient()
        let mods = event.modifierFlags
        let noMod = !mods.contains(.command) && !mods.contains(.control) && !mods.contains(.option)
        // F5 (96) or Cmd/Ctrl+Return starts the game from any page.
        if event.keyCode == 96 || ((event.keyCode == 36 || event.keyCode == 76) && (mods.contains(.command) || mods.contains(.control))) {
            startGame(); needsDisplay = true; return
        }
        // Ctrl+C (keyCode 8) cancels an active build, import, or optional-disc check.
        if event.keyCode == 8 && mods.contains(.control) && !mods.contains(.command) && !mods.contains(.option) {
            if canCancelTask { cancelBuild() }
            needsDisplay = true
            return
        }
        // Tab / Shift+Tab switches pages.
        if event.keyCode == 48 && noMod {
            switchPage(mods.contains(.shift) ? -1 : 1); needsDisplay = true; return
        }
        switch event.keyCode {
        case 123: applyDirection(-1, 0) // Left
        case 0 where noMod: applyDirection(-1, 0) // A
        case 124: applyDirection(1, 0) // Right
        case 2 where noMod: applyDirection(1, 0) // D
        case 126: applyDirection(0, -1) // Up
        case 13 where noMod: applyDirection(0, -1) // W
        case 125: applyDirection(0, 1) // Down
        case 1 where noMod: applyDirection(0, 1) // S
        case 12 where noMod, 116: switchPage(-1) // Q, PageUp
        case 14 where noMod, 121: switchPage(1) // E, PageDown
        case 36, 76, 49: accept() // Return, Enter, Space
        case 53 where !event.isARepeat: back(canClose: true) // Esc
        case 51: back(canClose: false) // Backspace never quits the window
        default: super.keyDown(with: event); return
        }
        needsDisplay = true
    }

    func hitTab(_ p: NSPoint) -> Int { tabs.firstIndex { !$0.isEmpty && $0.contains(p) } ?? -1 }
    func hitRow(_ p: NSPoint) -> Int {
        guard p.y >= listStartY, p.y < listBottom else { return -1 }
        for (i, rect) in rowRects.enumerated() where !rect.isEmpty && rect.contains(p) { return i }
        return -1
    }
    func hitSeg(_ rowIdx: Int, _ p: NSPoint) -> Int {
        guard rowIdx >= 0, rowIdx < segRects.count else { return -1 }
        for (s, rect) in segRects[rowIdx].enumerated() where rect.contains(p) { return s }
        return -1
    }

    func setHandCursor(_ hand: Bool) {
        guard hand != usingHandCursor else { return }
        usingHandCursor = hand
        (hand ? NSCursor.pointingHand : NSCursor.arrow).set()
    }

    override func mouseMoved(with event: NSEvent) {
        let p = convert(event.locationInWindow, from: nil)
        let m = hitTab(p), i = hitRow(p), s = hitSeg(i, p)
        let overCancel = !cancelRect.isEmpty && cancelRect.contains(p)
        let overPlay = !playRect.isEmpty && playRect.contains(p)
        let overReset = !resetRect.isEmpty && resetRect.contains(p)
        let overDiscord = !discordRect.isEmpty && discordRect.contains(p)
        setHandCursor(m >= 0 || i >= 0 || overCancel || overPlay || overReset || overDiscord)
        var dirty = false
        if m != hoverTab { hoverTab = m; dirty = true }
        if overCancel != hoverCancel { hoverCancel = overCancel; dirty = true }
        if overPlay != hoverPlay { hoverPlay = overPlay; dirty = true }
        if overReset != hoverReset { hoverReset = overReset; dirty = true }
        if overDiscord != hoverDiscord { hoverDiscord = overDiscord; dirty = true }
        if i != hoverRow || s != hoverSeg { hoverRow = i; hoverSeg = s; dirty = true }
        if i >= 0 && (i != row || !inPage) { row = i; inPage = true; dirty = true }
        if dirty { needsDisplay = true }
    }

    override func mouseExited(with event: NSEvent) {
        if hoverTab >= 0 || hoverRow >= 0 || hoverCancel || hoverPlay || hoverReset || hoverDiscord {
            hoverTab = -1; hoverRow = -1; hoverSeg = -1
            hoverCancel = false; hoverPlay = false; hoverReset = false; hoverDiscord = false
            needsDisplay = true
        }
        setHandCursor(false)
    }

    override func scrollWheel(with event: NSEvent) {
        guard maxScrollPx > 0.5 else { return }
        let delta: CGFloat = event.hasPreciseScrollingDeltas ? -event.scrollingDeltaY : (event.scrollingDeltaY > 0 ? -48 : event.scrollingDeltaY < 0 ? 48 : 0)
        if delta != 0 {
            let next = min(max(scrollPx + delta, 0), maxScrollPx)
            if abs(next - scrollPx) > 0.5 { scrollPx = next; needsDisplay = true }
        }
    }

    override func mouseDown(with event: NSEvent) {
        gamepadMode = false
        clearTransient()
        let p = convert(event.locationInWindow, from: nil)
        defer { needsDisplay = true }
        if !discordRect.isEmpty && discordRect.contains(p) {
            if let url = URL(string: LauncherView.discordUrl) { NSWorkspace.shared.open(url) }
            return
        }
        if !playRect.isEmpty && playRect.contains(p) { pressPrimaryCta(); return }
        if !resetRect.isEmpty && resetRect.contains(p) { resetCurrentPage(); return }
        if !cancelRect.isEmpty && cancelRect.contains(p) { cancelBuild(); return }
        let m = hitTab(p)
        if m >= 0 {
            if m != tab { tab = m; row = 0; scrollPx = 0; hoverRow = -1; hoverSeg = -1; resetArmedPage = -1 }
            inPage = true
            return
        }
        let i = hitRow(p)
        guard i >= 0, i < rows.count else { return }
        inPage = true
        row = i
        let r = rows[i]
        if let action = r.action { action() }
        else if r.isToggle { change(1) }
        else {
            let seg = hitSeg(i, p)
            if seg >= 0 && seg < r.names.count {
                r.index = seg
                if r === hitVoices && buildProcess != nil { hitVoicesEditedDuringTask = true }
                if r === voiceChat { voiceChatEdited = true }
                if r === textChat { textChatEdited = true }
                if r === cpuCostumes { cpuCostumesEdited = true }
                if r === gameRow { refreshGameState() }
            }
            else { change(1) }
        }
    }

    // Right-click never closes the launcher.
    override func rightMouseDown(with event: NSEvent) {}

    func text(_ s: String, _ f: NSFont, _ color: NSColor, _ rect: NSRect, _ align: NSTextAlignment = .left,
              shadow: Bool = false, oblique: CGFloat = 0) {
        let style = NSMutableParagraphStyle()
        style.alignment = align
        style.lineBreakMode = .byTruncatingTail
        var attributes: [NSAttributedString.Key: Any] = [.font: f, .foregroundColor: color, .paragraphStyle: style, .obliqueness: oblique]
        if shadow {
            let drop = NSShadow()
            drop.shadowColor = rgb(20, 14, 10, 230)
            drop.shadowOffset = NSSize(width: 2, height: -2)
            attributes[.shadow] = drop
        }
        let string = NSAttributedString(string: s, attributes: attributes)
        let height = min(rect.height, string.boundingRect(with: rect.size, options: [.usesLineFragmentOrigin]).height)
        string.draw(in: NSRect(x: rect.minX, y: rect.minY + (rect.height - height) / 2, width: rect.width, height: height))
    }

    func width(_ s: String, _ f: NSFont) -> CGFloat { NSAttributedString(string: s, attributes: [.font: f]).size().width }

    func rowDetail(_ r: Row) -> String? {
        if r === chooseGame { return gameSource.isEmpty ? "No ISO selected" : (gameSource as NSString).lastPathComponent }
        if r === importDiscRow { return importedDiscsSummaryText }
        if r === updateRow {
            if let p = pending { return "v\(p) available" }
            return updaterAvailable ? "Up to date" : "Source checkout"
        }
        return nil
    }

    func rowVerb(_ r: Row) -> String {
        return r.names.first ?? "Open"
    }

    override func draw(_ dirtyRect: NSRect) {
        let w = LauncherView.w, h = LauncherView.h, topH = LauncherView.topH, railW = LauncherView.railW
        let contentX = LauncherView.contentX, contentRight = LauncherView.contentRight, contentW = LauncherView.contentW
        let headerY = LauncherView.headerY, footerY = LauncherView.footerY, footerH = LauncherView.footerH
        let gold = rgb(229, 181, 123), goldHover = rgb(240, 198, 145)
        let ink = rgb(243, 236, 228), inkSoft = rgb(206, 196, 187), muted = rgb(158, 147, 137), darkInk = rgb(26, 19, 13)
        let readyDot = rgb(107, 203, 139), danger = rgb(201, 77, 69), dangerHover = rgb(222, 95, 86), chrome = rgb(226, 228, 228)
        let hairline = rgb(255, 255, 255, 18)

        // Obsidian base + softened atmospheric backdrop across right workspace.
        rgb(16, 13, 12).setFill()
        bounds.fill()
        background?.draw(in: bounds, from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
        NSGradient(starting: rgb(16, 13, 12, 236), ending: rgb(16, 13, 12, 212))?
            .draw(in: NSRect(x: railW, y: topH, width: w - railW, height: h - topH), angle: 0)

        // Left navigation rail.
        rgb(18, 15, 14, 248).setFill()
        NSRect(x: 0, y: topH, width: railW, height: h - topH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: railW, y: topH, width: 1, height: h - topH).fill(using: .sourceOver)

        // Slim top status bar.
        rgb(14, 12, 11, 248).setFill()
        NSRect(x: 0, y: 0, width: w, height: topH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: 0, y: topH, width: w, height: 1).fill(using: .sourceOver)

        let brand = doa1uSelected ? "DEAD OR ALIVE 1 ULTIMATE" : "DEAD OR ALIVE 2 ULTIMATE"
        let brandW = width(brand, smallFont)
        text(brand, smallFont, inkSoft, NSRect(x: 18, y: 0, width: brandW + 4, height: topH))
        let dotX = 18 + brandW + 14
        (pending != nil || needsRebuild || updateBuild || !built || discMissingDoa1u ? gold : readyDot).setFill()
        NSBezierPath(ovalIn: NSRect(x: dotX, y: topH / 2 - 3.5, width: 7, height: 7)).fill()
        let statusLabel = updateBuild ? "Rebuilding..." : needsRebuild ? "Rebuild needed" : discMissingDoa1u ? "Doa1.xbe missing on disc" : pending != nil ? "Update available" : (built ? "Ready to play" : "Not built yet")
        text(statusLabel, metaFont, muted, NSRect(x: dotX + 12, y: 0, width: 220, height: topH))

        // Left navigation items.
        var ny = topH + 16
        tabs = pages.enumerated().map { m, p in
            if !isPageVisible(m) { return .zero }
            let nr = NSRect(x: 12, y: ny, width: railW - 24, height: 38)
            let active = m == tab, hovered = m == hoverTab
            let path = NSBezierPath(roundedRect: nr, xRadius: 7, yRadius: 7)
            if active {
                (inPage ? rgb(229, 181, 123, 28) : rgb(229, 181, 123, 52)).setFill()
                path.fill()
                (inPage ? rgb(229, 181, 123, 75) : gold).setStroke()
                path.lineWidth = 1.25
                path.stroke()
            } else if hovered {
                rgb(255, 255, 255, 14).setFill()
                path.fill()
            }
            text(p.name, active ? navFont : rowFont, active || hovered ? ink : inkSoft,
                 NSRect(x: nr.minX + 14, y: nr.minY, width: nr.width - 36, height: nr.height))
            if active || (m == LauncherView.updatePage && pending != nil) {
                gold.setFill()
                NSBezierPath(ovalIn: NSRect(x: nr.maxX - 18, y: nr.midY - 3, width: 6, height: 6)).fill()
            }
            ny += 42
            return nr
        }

        // Bottom pinned primary Play CTA + quiet Discord link.
        hairline.setFill()
        NSRect(x: 16, y: h - 118, width: railW - 32, height: 1).fill(using: .sourceOver)
        playRect = NSRect(x: 14, y: h - 104, width: railW - 28, height: 42)
        let building = buildProcess != nil || planningOptional
        let canPlay = built && !needsRebuild && !building && !installing && !supportRunning
        let primaryGold = canPlay || ((!built || needsRebuild) && !building && !installing && !supportRunning)
        let playPath = NSBezierPath(roundedRect: playRect, xRadius: 8, yRadius: 8)
        (primaryGold ? (hoverPlay ? goldHover : gold) : (hoverPlay ? rgb(255, 255, 255, 28) : rgb(255, 255, 255, 16))).setFill()
        playPath.fill()
        if !primaryGold { rgb(255, 255, 255, 36).setStroke(); playPath.lineWidth = 1; playPath.stroke() }
        let ctaLabel = ((buildProcess != nil && taskKind != .build) || supportRunning) ? "Working..."
            : (building ? (updateBuild ? "Rebuilding..." : "Building...")
            : (needsRebuild ? "Rebuild" : (built ? "Play" : "Choose ISO")))
        text(ctaLabel, ctaFont, primaryGold ? darkInk : ink, playRect, .center)
        if canPlay {
            text(gamepadMode ? "START" : "F5", smallFont, rgb(26, 19, 13, 150),
                 NSRect(x: playRect.minX, y: playRect.minY, width: playRect.width - 12, height: playRect.height), .right)
        }

        discordRect = NSRect(x: 14, y: h - 50, width: railW - 28, height: 32)
        if hoverDiscord {
            rgb(88, 101, 242, 48).setFill()
            NSBezierPath(roundedRect: discordRect, xRadius: 6, yRadius: 6).fill()
        }
        text("Join Discord", metaFont, hoverDiscord ? ink : muted,
             NSRect(x: discordRect.minX + 14, y: discordRect.minY, width: discordRect.width - 20, height: discordRect.height))

        // Right workspace header or Game hero banner.
        let page = pages[tab]
        resetRect = .zero
        if tab == LauncherView.gamePage {
            let hero = NSRect(x: contentX, y: headerY, width: contentW, height: LauncherView.gameHeroH)
            let heroPath = NSBezierPath(roundedRect: hero, xRadius: 10, yRadius: 10)
            NSGraphicsContext.saveGraphicsState()
            heroPath.addClip()
            if let bg = background {
                let sz = bg.size
                let src = NSRect(x: sz.width * 0.25, y: sz.height * 0.45, width: sz.width * 0.75, height: sz.height * 0.50)
                bg.draw(in: hero, from: src, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
            }
            NSGradient(colors: [rgb(14, 11, 10, 20), rgb(14, 11, 10, 90), rgb(14, 11, 10, 238)],
                       atLocations: [0, 0.55, 1], colorSpace: .sRGB)?.draw(in: hero, angle: 90)
            let numeral = doa1uSelected ? "1" : "2"
            let logoRight = hero.maxX - 22, two = width(numeral, bigFont)
            text(numeral, bigFont, chrome, NSRect(x: hero.minX, y: hero.minY + 14, width: logoRight - hero.minX, height: 58), .right, shadow: true, oblique: 0.2)
            text("DEAD OR ALIVE", logoFont, chrome, NSRect(x: hero.minX, y: hero.minY + 28, width: logoRight - hero.minX - two - 6, height: 36), .right, shadow: true, oblique: 0.2)
            text("ULTIMATE", ultimateFont, chrome, NSRect(x: hero.minX, y: hero.minY + 66, width: logoRight - hero.minX - 4, height: 24), .right, shadow: true)
            let heroTitle = discMissingDoa1u ? "DOA1U Unavailable" : (built ? "Ready to Fight" : "Build Required")
            let summary = "\(resolution.names[resolution.index])  \u{00B7}  \(displayMode.names[displayMode.index])  \u{00B7}  \(screen.names[screen.index])  \u{00B7}  \(surround.names[surround.index])"
            let heroSub = built ? summary
                : discMissingDoa1u ? "No Doa1.xbe found on the imported disc"
                : doa1uSelected ? "DOA1 Ultimate is not built yet. Choose or drop your Disc 2 ISO"
                : chooseGame.info
            text(heroTitle, titleFont, ink, NSRect(x: hero.minX + 20, y: hero.maxY - 56, width: hero.width - 40, height: 26))
            text(heroSub, metaFont, inkSoft, NSRect(x: hero.minX + 20, y: hero.maxY - 28, width: hero.width - 40, height: 20))
            NSGraphicsContext.restoreGraphicsState()
            rgb(255, 255, 255, 28).setStroke()
            heroPath.lineWidth = 1
            heroPath.stroke()
        } else {
            let headTextW = page.hasDefaults ? contentW - 140 : contentW
            text(page.name, titleFont, ink, NSRect(x: contentX, y: headerY - 2, width: headTextW, height: 26))
            text(pageSubtitle(tab), metaFont, muted, NSRect(x: contentX, y: headerY + 25, width: headTextW, height: 18))
            if page.hasDefaults {
                let armed = resetArmedPage == tab && Date() < resetArmedUntil
                let resetLabel = armed ? "Confirm Reset?" : "Reset Defaults"
                let rw = width(resetLabel, ctrlFont) + 24
                resetRect = NSRect(x: contentRight - rw, y: headerY + 4, width: rw, height: 28)
                let rp = NSBezierPath(roundedRect: resetRect, xRadius: 6, yRadius: 6)
                (armed ? rgb(229, 181, 123, 56) : (hoverReset ? rgb(255, 255, 255, 24) : rgb(255, 255, 255, 12))).setFill()
                rp.fill()
                (armed ? gold : (hoverReset ? rgb(255, 255, 255, 50) : rgb(255, 255, 255, 24))).setStroke()
                rp.lineWidth = 1
                rp.stroke()
                text(resetLabel, ctrlFont, armed ? gold : (hoverReset ? ink : inkSoft), resetRect, .center)
            }
            hairline.setFill()
            NSRect(x: contentX, y: LauncherView.listTopY - 8, width: contentW, height: 1).fill(using: .sourceOver)
        }

        // Scrollable grouped rows list.
        clampScroll()
        let (yTops, totalH) = computeRowLayout()
        let listTop = listStartY, listBot = listBottom, rh = currentRowH
        let hasScroll = maxScrollPx > 1
        let listRight = hasScroll ? contentRight - 14 : contentRight
        rowRects = Array(repeating: .zero, count: rows.count)
        segRects = Array(repeating: [], count: rows.count)

        NSGraphicsContext.saveGraphicsState()
        NSBezierPath(rect: NSRect(x: contentX - 2, y: listTop, width: contentW + 4, height: max(1, listBot - listTop))).addClip()
        for (i, r) in rows.enumerated() {
            let ry = listTop + yTops[i] - scrollPx
            if let sec = r.section {
                let sy = ry - LauncherView.sectionH
                if sy + LauncherView.sectionH >= listTop && sy <= listBot {
                    let sw = width(sec, sectionFont)
                    text(sec, sectionFont, muted, NSRect(x: contentX + 2, y: sy, width: sw + 6, height: LauncherView.sectionH))
                    hairline.setFill()
                    NSRect(x: contentX + sw + 14, y: sy + LauncherView.sectionH / 2 + 1, width: max(0, listRight - (contentX + sw + 14)), height: 1).fill(using: .sourceOver)
                }
            }
            if ry + rh < listTop || ry > listBot { continue }

            let rr = NSRect(x: contentX, y: ry, width: listRight - contentX, height: rh)
            rowRects[i] = rr
            let selected = inPage && i == row, hovered = i == hoverRow
            if selected || hovered {
                let rp = NSBezierPath(roundedRect: rr, xRadius: 6, yRadius: 6)
                (selected ? rgb(229, 181, 123, 24) : rgb(255, 255, 255, 11)).setFill()
                rp.fill()
                if selected { rgb(229, 181, 123, 72).setStroke(); rp.lineWidth = 1; rp.stroke() }
            }

            text(r.label, selected ? rowBoldFont : rowFont, selected ? ink : inkSoft,
                 NSRect(x: rr.minX + 12, y: rr.minY, width: 210, height: rr.height))

            if r.action != nil {
                let verb = rowVerb(r)
                let bw = max(88, width(verb, ctrlFont) + 26)
                let btn = NSRect(x: rr.maxX - bw - 8, y: rr.minY + (rr.height - 26) / 2, width: bw, height: 26)
                segRects[i] = [btn]
                let fill = hovered ? rgb(229, 181, 123, 44) : (selected ? rgb(255, 255, 255, 26) : rgb(255, 255, 255, 16))
                let borderCol = hovered ? rgb(229, 181, 123, 150) : rgb(255, 255, 255, 34)
                let bp = NSBezierPath(roundedRect: btn, xRadius: 6, yRadius: 6)
                fill.setFill(); bp.fill()
                borderCol.setStroke(); bp.lineWidth = 1; bp.stroke()
                text(verb, ctrlFont, ink, btn, .center)
                if let detail = rowDetail(r) {
                    text(detail, metaFont, muted, NSRect(x: rr.minX + 190, y: rr.minY, width: max(20, btn.minX - (rr.minX + 204)), height: rr.height), .right)
                }
            } else if r.isToggle {
                let on = r.index == 1
                let track = NSRect(x: rr.maxX - 52, y: rr.minY + (rr.height - 22) / 2, width: 42, height: 22)
                segRects[i] = [track]
                let state = r.names.indices.contains(r.index) ? r.names[r.index] : (on ? "On" : "Off")
                let maxStateW = max(38, track.minX - 8 - (rr.minX + 226))
                let stateW = min(maxStateW, max(38, width(state, metaFont) + 4))
                text(state, metaFont, on ? gold : muted, NSRect(x: track.minX - stateW - 8, y: rr.minY, width: stateW, height: rr.height), .right)
                let tp = NSBezierPath(roundedRect: track, xRadius: 11, yRadius: 11)
                (on ? gold : rgb(255, 255, 255, 20)).setFill(); tp.fill()
                (on ? gold : rgb(255, 255, 255, 42)).setStroke(); tp.lineWidth = 1; tp.stroke()
                let kx = on ? track.maxX - 19 : track.minX + 3
                (on ? darkInk : ink).setFill()
                NSBezierPath(ovalIn: NSRect(x: kx, y: track.minY + 3, width: 16, height: 16)).fill()
            } else {
                let sws = r.names.map { max(46, width($0, ctrlFont) + 20) }
                let totalSegW = sws.reduce(0, +)
                let trayH: CGFloat = 26, trayX = rr.maxX - totalSegW - 8, trayY = rr.minY + (rr.height - trayH) / 2
                let tray = NSRect(x: trayX, y: trayY, width: totalSegW, height: trayH)
                let trayPath = NSBezierPath(roundedRect: tray, xRadius: 6, yRadius: 6)
                rgb(255, 255, 255, 11).setFill(); trayPath.fill()
                var segs: [NSRect] = []
                var sx = trayX
                for (s, name) in r.names.enumerated() {
                    let sr = NSRect(x: sx, y: trayY, width: sws[s], height: trayH)
                    segs.append(sr)
                    let active = s == r.index, segHot = hovered && hoverSeg == s
                    if active {
                        (selected || segHot ? goldHover : gold).setFill()
                        NSBezierPath(roundedRect: sr.insetBy(dx: 1.5, dy: 1.5), xRadius: 4.5, yRadius: 4.5).fill()
                    } else if segHot {
                        rgb(255, 255, 255, 22).setFill()
                        NSBezierPath(roundedRect: sr.insetBy(dx: 1.5, dy: 1.5), xRadius: 4.5, yRadius: 4.5).fill()
                    }
                    text(name, ctrlFont, active ? darkInk : (segHot ? ink : inkSoft), sr, .center)
                    sx += sws[s]
                }
                rgb(255, 255, 255, 24).setStroke(); trayPath.lineWidth = 1; trayPath.stroke()
                segRects[i] = segs
            }
        }
        NSGraphicsContext.restoreGraphicsState()

        if hasScroll {
            let trackX = contentRight - 5, viewH = max(40, listBot - listTop)
            let thumbH = max(28, viewH * viewH / max(viewH, totalH))
            let thumbY = listTop + (viewH - thumbH) * (scrollPx / maxScrollPx)
            rgb(255, 255, 255, 20).setFill()
            NSBezierPath(roundedRect: NSRect(x: trackX, y: listTop, width: 4, height: viewH), xRadius: 2, yRadius: 2).fill()
            rgb(229, 181, 123, 150).setFill()
            NSBezierPath(roundedRect: NSRect(x: trackX, y: thumbY, width: 4, height: thumbH), xRadius: 2, yRadius: 2).fill()
        }

        // Dedicated task progress strip above the footer during builds/updates.
        cancelRect = .zero
        if hasTaskBar {
            let strip = NSRect(x: contentX, y: LauncherView.taskBarY, width: contentW, height: LauncherView.taskBarH)
            let sp = NSBezierPath(roundedRect: strip, xRadius: 6, yRadius: 6)
            rgb(229, 181, 123, 28).setFill(); sp.fill()
            rgb(229, 181, 123, 85).setStroke(); sp.lineWidth = 1; sp.stroke()
            var textRight = strip.maxX - 10
            if canCancelTask {
                let cw = max(68, width("Cancel", ctrlFont) + 22)
                cancelRect = NSRect(x: strip.maxX - cw - 4, y: strip.minY + 3, width: cw, height: strip.height - 6)
                (hoverCancel ? dangerHover : danger).setFill()
                NSBezierPath(roundedRect: cancelRect, xRadius: 5, yRadius: 5).fill()
                text("Cancel", ctrlFont, .white, cancelRect, .center)
                textRight = cancelRect.minX - 8
            }
            text(taskProgress ?? "Working...", ctrlFont, gold,
                 NSRect(x: strip.minX + 12, y: strip.minY, width: max(40, textRight - (strip.minX + 12)), height: strip.height))
        }

        // Calm footer: description of hovered/selected row on the left, subtle hints on the right.
        rgb(14, 12, 11, 238).setFill()
        NSRect(x: railW + 1, y: footerY, width: w - railW - 1, height: footerH).fill(using: .sourceOver)
        hairline.setFill()
        NSRect(x: railW + 1, y: footerY, width: w - railW - 1, height: 1).fill(using: .sourceOver)

        let infoRow = hoverRow >= 0 && hoverRow < rows.count ? hoverRow : row
        let info = notice ?? (inPage && infoRow >= 0 && infoRow < rows.count
            ? (rows[infoRow] === playRow && !doa1uSelected ? playHint : rows[infoRow].info) : pageSubtitle(tab))
        let hint = canCancelTask
            ? (gamepadMode
                ? (playstationPad ? "L1/R1 Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Square Cancel" : "LB/RB Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  X Cancel")
                : "Q/E Tab  \u{00B7}  Arrows Adjust  \u{00B7}  Ctrl+C Cancel")
            : (gamepadMode
                ? (playstationPad ? "L1/R1 Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Start Play" : "LB/RB Tab  \u{00B7}  D-Pad Adjust  \u{00B7}  Start Play")
                : "Q/E Tab  \u{00B7}  Arrows Adjust  \u{00B7}  F5 Play")
        let hintW = width(hint, smallFont) + 8
        text(hint, smallFont, muted, NSRect(x: contentRight - hintW, y: footerY, width: hintW, height: footerH), .right)
        let style = NSMutableParagraphStyle()
        style.lineBreakMode = .byWordWrapping
        let infoRect = NSRect(x: contentX, y: footerY + 10, width: max(120, contentRight - hintW - contentX - 18), height: footerH - 14)
        NSAttributedString(string: info, attributes: [.font: metaFont, .foregroundColor: notice != nil ? gold : inkSoft, .paragraphStyle: style])
            .draw(with: infoRect, options: [.usesLineFragmentOrigin, .truncatesLastVisibleLine])
    }
}

struct BindingSpec {
    let jsonKey: String
    let label: String
    let defaultKey: String
}

struct KeyboardJSONEntry {
    var key: String
    var rawValue: String
}

final class KeyBindingsView: NSView {
    static let dialogWidth: CGFloat = 540, dialogHeight: CGFloat = 430
    static let specs: [BindingSpec] = [
        BindingSpec(jsonKey: "a", label: "A", defaultKey: "Z"),
        BindingSpec(jsonKey: "b", label: "B", defaultKey: "X"),
        BindingSpec(jsonKey: "x", label: "X", defaultKey: "A"),
        BindingSpec(jsonKey: "y", label: "Y", defaultKey: "S"),
        BindingSpec(jsonKey: "white", label: "White", defaultKey: "Q"),
        BindingSpec(jsonKey: "black", label: "Black", defaultKey: "W"),
        BindingSpec(jsonKey: "ltrig", label: "L Trigger", defaultKey: "E"),
        BindingSpec(jsonKey: "rtrig", label: "R Trigger", defaultKey: "R"),
        BindingSpec(jsonKey: "up", label: "D-Pad Up", defaultKey: "Up"),
        BindingSpec(jsonKey: "down", label: "D-Pad Down", defaultKey: "Down"),
        BindingSpec(jsonKey: "left", label: "D-Pad Left", defaultKey: "Left"),
        BindingSpec(jsonKey: "right", label: "D-Pad Right", defaultKey: "Right"),
        BindingSpec(jsonKey: "start", label: "Start", defaultKey: "Enter"),
        BindingSpec(jsonKey: "back", label: "Back", defaultKey: "Backspace"),
        // The menus' Confirm and Cancel: A and B outside fights, so they may share keys with the buttons.
        BindingSpec(jsonKey: "confirm", label: "Confirm", defaultKey: "Z"),
        BindingSpec(jsonKey: "cancel", label: "Cancel", defaultKey: "X"),
    ]
    static let firstMenuKey = 14

    var bindings: [String] = []
    var listening = -1
    var hint = "Click a key to rebind it. Click it again to cancel."
    var onFinish: ((NSApplication.ModalResponse) -> Void)?
    var bindingRects: [NSRect] = []
    var defaultsRect: NSRect = .zero
    var cancelRect: NSRect = .zero
    var saveRect: NSRect = .zero
    var hoverBinding = -1
    var hoverDefaults = false, hoverCancel = false, hoverSave = false
    var usingHandCursor = false

    let titleFont = NSFont.systemFont(ofSize: 20, weight: .bold)
    let labelFont = NSFont.systemFont(ofSize: 12.5, weight: .semibold)
    let buttonFont = NSFont.systemFont(ofSize: 12, weight: .semibold)
    let hintFont = NSFont.systemFont(ofSize: 12, weight: .regular)

    override var isFlipped: Bool { true }
    override var acceptsFirstResponder: Bool { true }

    override init(frame: NSRect) {
        super.init(frame: frame)
        loadBindings()
        bindingRects = Array(repeating: NSRect.zero, count: Self.specs.count)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self, userInfo: nil))
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    static func sameKind(_ i: Int, _ j: Int) -> Bool {
        (i >= firstMenuKey) == (j >= firstMenuKey)
    }

    static func setMenuKey(_ menu: inout [String], _ m: Int, _ key: String) {
        for k in menu.indices where menu[k].caseInsensitiveCompare(key) == .orderedSame {
            menu[k] = menu[m]
        }
        menu[m] = key
    }

    static func canonicalKeyName(_ name: String) -> String? {
        if name.isEmpty { return nil }
        if name.count == 1 {
            let upper = name.uppercased()
            if upper.count == 1, let scalar = upper.unicodeScalars.first,
               (scalar.value >= 0x41 && scalar.value <= 0x5A) || (scalar.value >= 0x30 && scalar.value <= 0x39) {
                return upper
            }
            return nil
        }
        let named = ["Backspace", "Tab", "Enter", "Shift", "Ctrl", "Esc", "Space",
                     "Left", "Up", "Right", "Down",
                     "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F12"]
        for each in named where name.caseInsensitiveCompare(each) == .orderedSame { return each }
        return nil
    }

    static func skipWhitespace(_ bytes: [UInt8], _ at: inout Int) {
        while at < bytes.count {
            let b = bytes[at]
            if b == 0x20 || b == 0x09 || b == 0x0D || b == 0x0A { at += 1 } else { break }
        }
    }

    // Top-level keys and raw values in file order, preserving unrelated keys when saving.
    static func parseEntries(_ text: String) -> [KeyboardJSONEntry]? {
        let bytes = Array(text.utf8)
        var at = 0
        skipWhitespace(bytes, &at)
        guard at < bytes.count, bytes[at] == 0x7B else { return nil }
        at += 1
        var entries: [KeyboardJSONEntry] = []
        while true {
            skipWhitespace(bytes, &at)
            guard at < bytes.count else { return nil }
            if bytes[at] == 0x7D { return entries }
            guard bytes[at] == 0x22 else { return nil }
            let keyStart = at + 1
            at += 1
            var closed = false
            while at < bytes.count {
                let b = bytes[at]
                if b == 0x5C {
                    at += 2
                    continue
                }
                if b == 0x22 {
                    closed = true
                    break
                }
                at += 1
            }
            guard closed, at < bytes.count else { return nil }
            let key = String(decoding: bytes[keyStart..<at], as: UTF8.self)
            at += 1
            skipWhitespace(bytes, &at)
            guard at < bytes.count, bytes[at] == 0x3A else { return nil }
            at += 1
            skipWhitespace(bytes, &at)
            guard at < bytes.count else { return nil }
            let valueStart = at
            var depth = 0
            var quoted = false
            while at < bytes.count {
                let b = bytes[at]
                if quoted {
                    if b == 0x5C {
                        at += 2
                        continue
                    }
                    if b == 0x22 { quoted = false }
                    at += 1
                    continue
                }
                if b == 0x22 {
                    quoted = true
                    at += 1
                    continue
                }
                if b == 0x7B || b == 0x5B {
                    depth += 1
                    at += 1
                    continue
                }
                if b == 0x7D || b == 0x5D {
                    if depth == 0 { break }
                    depth -= 1
                    at += 1
                    continue
                }
                if b == 0x2C && depth == 0 { break }
                at += 1
            }
            guard at < bytes.count else { return nil }
            var valueEnd = at
            while valueEnd > valueStart {
                let b = bytes[valueEnd - 1]
                if b == 0x20 || b == 0x09 || b == 0x0D || b == 0x0A { valueEnd -= 1 } else { break }
            }
            guard valueEnd > valueStart else { return nil }
            let rawValue = String(decoding: bytes[valueStart..<valueEnd], as: UTF8.self)
            entries.append(KeyboardJSONEntry(key: key, rawValue: rawValue))
            if bytes[at] == 0x7D { return entries }
            guard bytes[at] == 0x2C else { return nil }
            at += 1
        }
    }

    static func decodeJSONString(_ raw: String) -> String? {
        let bytes = Array(raw.utf8)
        guard bytes.count >= 2, bytes[0] == 0x22, bytes[bytes.count - 1] == 0x22 else { return nil }
        var out: [UInt8] = []
        var i = 1
        let end = bytes.count - 1
        while i < end {
            let b = bytes[i]
            if b == 0x5C {
                guard i + 1 < end else { return nil }
                i += 1
                let esc = bytes[i]
                switch esc {
                case 0x22: out.append(0x22)
                case 0x5C: out.append(0x5C)
                case 0x2F: out.append(0x2F)
                case 0x62: out.append(0x08)
                case 0x66: out.append(0x0C)
                case 0x6E: out.append(0x0A)
                case 0x72: out.append(0x0D)
                case 0x74: out.append(0x09)
                default: return nil
                }
            } else {
                out.append(b)
            }
            i += 1
        }
        return String(decoding: out, as: UTF8.self)
    }

    func loadBindings() {
        bindings = Self.specs.map { $0.defaultKey }
        guard let data = try? Data(contentsOf: keyboardURL),
              let text = String(data: data, encoding: .utf8),
              let entries = Self.parseEntries(text) else { return }
        var given = Array(repeating: false, count: Self.specs.count)
        for i in Self.specs.indices {
            guard let entry = entries.first(where: { $0.key == Self.specs[i].jsonKey }),
                  let decoded = Self.decodeJSONString(entry.rawValue) else { continue }
            if decoded.isEmpty {
                bindings[i] = ""
                given[i] = true
            } else if let canonical = Self.canonicalKeyName(decoded) {
                bindings[i] = canonical
                given[i] = true
            }
        }
        // Replay the game's menu keys: A's and B's keys from a file before them, then "confirm" and
        // "cancel" in file order, each swapping with the other menu key that held it.
        let menuCount = Self.specs.count - Self.firstMenuKey
        var menu = (0..<menuCount).map { Self.specs[Self.firstMenuKey + $0].defaultKey }
        for m in 0..<menuCount where given[m] && !bindings[m].isEmpty {
            Self.setMenuKey(&menu, m, bindings[m])
        }
        for entry in entries {
            for m in 0..<menuCount {
                if entry.key == Self.specs[Self.firstMenuKey + m].jsonKey && given[Self.firstMenuKey + m] && !bindings[Self.firstMenuKey + m].isEmpty {
                    Self.setMenuKey(&menu, m, bindings[Self.firstMenuKey + m])
                }
            }
        }
        for m in 0..<menuCount {
            bindings[Self.firstMenuKey + m] = menu[m]
            given[Self.firstMenuKey + m] = true
        }
        for i in Self.specs.indices {
            for j in Self.specs.indices {
                if !given[i] && given[j] && Self.sameKind(i, j) && !bindings[i].isEmpty &&
                    bindings[i].caseInsensitiveCompare(bindings[j]) == .orderedSame {
                    bindings[i] = ""
                }
            }
        }
    }

    func saveBindings() -> String? {
        let manager = FileManager.default
        var entries: [KeyboardJSONEntry] = []
        if manager.fileExists(atPath: keyboardURL.path) {
            guard let text = try? String(contentsOf: keyboardURL, encoding: .utf8) else {
                return "Cannot read private/keyboard.json"
            }
            if !text.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
                guard let existing = Self.parseEntries(text) else { return "Cannot read private/keyboard.json" }
                entries = existing
            }
        }
        for i in Self.specs.indices {
            // The game refuses an empty Confirm or Cancel, so write the default instead.
            var key = bindings[i]
            if key.isEmpty && i >= Self.firstMenuKey { key = Self.specs[i].defaultKey }
            let escaped = key.replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
            let raw = "\"" + escaped + "\""
            let jsonKey = Self.specs[i].jsonKey
            if let index = entries.firstIndex(where: { $0.key == jsonKey }) {
                entries[index].rawValue = raw
            } else {
                entries.append(KeyboardJSONEntry(key: jsonKey, rawValue: raw))
            }
        }
        var text = "{\n"
        for (i, entry) in entries.enumerated() {
            text += (i == 0 ? "  \"" : ",\n  \"") + entry.key + "\": " + entry.rawValue
        }
        text += "\n}\n"
        do {
            try manager.createDirectory(at: keyboardURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            try text.write(to: keyboardURL, atomically: true, encoding: .utf8)
        } catch {
            return "Cannot write private/keyboard.json"
        }
        return nil
    }

    func resetBindings() {
        listening = -1
        bindings = Self.specs.map { $0.defaultKey }
        hint = "Defaults restored. Click Save to keep them."
        needsDisplay = true
    }

    func toggleListen(_ index: Int) {
        guard index >= 0, index < Self.specs.count else { return }
        if listening == index {
            listening = -1
            hint = "Click a key to rebind it. Click it again to cancel."
        } else {
            listening = index
            hint = "Press the new key for \(Self.specs[index].label)..."
        }
        needsDisplay = true
    }

    func applyKey(_ name: String) {
        guard listening >= 0, listening < Self.specs.count else { return }
        let index = listening
        for i in Self.specs.indices {
            if i != index && Self.sameKind(i, index) && bindings[i].caseInsensitiveCompare(name) == .orderedSame {
                bindings[i] = bindings[index]
            }
        }
        bindings[index] = name
        listening = -1
        hint = "Click a key to rebind it. Click it again to cancel."
        needsDisplay = true
    }

    static func keyName(from keyCode: UInt16) -> String? {
        switch keyCode {
        case 0: return "A"
        case 11: return "B"
        case 8: return "C"
        case 2: return "D"
        case 14: return "E"
        case 3: return "F"
        case 5: return "G"
        case 4: return "H"
        case 34: return "I"
        case 38: return "J"
        case 40: return "K"
        case 37: return "L"
        case 46: return "M"
        case 45: return "N"
        case 31: return "O"
        case 35: return "P"
        case 12: return "Q"
        case 15: return "R"
        case 1: return "S"
        case 17: return "T"
        case 32: return "U"
        case 9: return "V"
        case 13: return "W"
        case 7: return "X"
        case 16: return "Y"
        case 6: return "Z"
        case 29: return "0"
        case 18: return "1"
        case 19: return "2"
        case 20: return "3"
        case 21: return "4"
        case 23: return "5"
        case 22: return "6"
        case 26: return "7"
        case 28: return "8"
        case 25: return "9"
        case 51: return "Backspace"
        case 48: return "Tab"
        case 36: return "Enter" // the game has no keypad Enter
        case 56, 60: return "Shift"
        case 59, 62: return "Ctrl"
        case 53: return "Esc"
        case 49: return "Space"
        case 123: return "Left"
        case 126: return "Up"
        case 124: return "Right"
        case 125: return "Down"
        case 122: return "F1"
        case 120: return "F2"
        case 99: return "F3"
        case 118: return "F4"
        case 96: return "F5"
        case 97: return "F6"
        case 98: return "F7"
        case 100: return "F8"
        case 101: return "F9"
        case 111: return "F12"
        default: return nil
        }
    }

    override func keyDown(with event: NSEvent) {
        // A held key must not bind itself or close the editor.
        if event.isARepeat { return }
        if listening >= 0 {
            if let name = Self.keyName(from: event.keyCode) { applyKey(name) }
            return
        }
        if event.keyCode == 53 { cancelDialog() }
    }

    override func flagsChanged(with event: NSEvent) {
        guard listening >= 0 else { return }
        let mods = event.modifierFlags
        if (event.keyCode == 56 || event.keyCode == 60) && mods.contains(.shift) {
            applyKey("Shift")
        } else if (event.keyCode == 59 || event.keyCode == 62) && mods.contains(.control) {
            applyKey("Ctrl")
        }
    }

    func saveBindingsAndClose() {
        if let error = saveBindings() {
            hint = error
            needsDisplay = true
            return
        }
        setHandCursor(false)
        onFinish?(.OK)
    }

    func cancelDialog() {
        setHandCursor(false)
        onFinish?(.cancel)
    }

    func setHandCursor(_ hand: Bool) {
        guard hand != usingHandCursor else { return }
        usingHandCursor = hand
        (hand ? NSCursor.pointingHand : NSCursor.arrow).set()
    }

    override func mouseMoved(with event: NSEvent) {
        let p = convert(event.locationInWindow, from: nil)
        var hotBinding = -1
        for (i, rect) in bindingRects.enumerated() where !rect.isEmpty && rect.contains(p) {
            hotBinding = i
            break
        }
        let overDefaults = !defaultsRect.isEmpty && defaultsRect.contains(p)
        let overCancel = !cancelRect.isEmpty && cancelRect.contains(p)
        let overSave = !saveRect.isEmpty && saveRect.contains(p)
        setHandCursor(hotBinding >= 0 || overDefaults || overCancel || overSave)
        if hotBinding != hoverBinding || overDefaults != hoverDefaults || overCancel != hoverCancel || overSave != hoverSave {
            hoverBinding = hotBinding
            hoverDefaults = overDefaults
            hoverCancel = overCancel
            hoverSave = overSave
            needsDisplay = true
        }
    }

    override func mouseExited(with event: NSEvent) {
        if hoverBinding >= 0 || hoverDefaults || hoverCancel || hoverSave {
            hoverBinding = -1
            hoverDefaults = false
            hoverCancel = false
            hoverSave = false
            needsDisplay = true
        }
        setHandCursor(false)
    }

    override func mouseDown(with event: NSEvent) {
        _ = window?.makeFirstResponder(self)
        let p = convert(event.locationInWindow, from: nil)
        for (i, rect) in bindingRects.enumerated() where !rect.isEmpty && rect.contains(p) {
            toggleListen(i)
            return
        }
        if !defaultsRect.isEmpty && defaultsRect.contains(p) { resetBindings(); return }
        if !cancelRect.isEmpty && cancelRect.contains(p) { cancelDialog(); return }
        if !saveRect.isEmpty && saveRect.contains(p) { saveBindingsAndClose(); return }
    }

    func drawText(_ s: String, _ f: NSFont, _ color: NSColor, _ rect: NSRect, _ align: NSTextAlignment = .left) {
        let style = NSMutableParagraphStyle()
        style.alignment = align
        style.lineBreakMode = .byTruncatingTail
        let attributes: [NSAttributedString.Key: Any] = [.font: f, .foregroundColor: color, .paragraphStyle: style]
        let string = NSAttributedString(string: s, attributes: attributes)
        let height = min(rect.height, string.boundingRect(with: rect.size, options: [.usesLineFragmentOrigin]).height)
        string.draw(in: NSRect(x: rect.minX, y: rect.minY + (rect.height - height) / 2, width: rect.width, height: height))
    }

    func drawActionButton(_ rect: NSRect, _ title: String, hovered: Bool, primary: Bool) {
        let fill = primary ? (hovered ? rgb(186, 74, 52) : rgb(164, 58, 36))
            : (hovered ? rgb(72, 58, 50) : rgb(52, 42, 38))
        let border = primary ? rgb(206, 114, 86) : rgb(120, 98, 84)
        let path = NSBezierPath(roundedRect: rect, xRadius: 5, yRadius: 5)
        fill.setFill()
        path.fill()
        border.setStroke()
        path.lineWidth = 1
        path.stroke()
        drawText(title, buttonFont, rgb(248, 240, 230), rect, .center)
    }

    override func draw(_ dirtyRect: NSRect) {
        let w = bounds.width, h = bounds.height
        let margin: CGFloat = 22
        let ink = rgb(248, 240, 230), labelInk = rgb(228, 218, 208), muted = rgb(196, 180, 166)
        rgb(24, 20, 18).setFill()
        bounds.fill()
        drawText("Key Bindings", titleFont, ink, NSRect(x: margin, y: 12, width: w - margin * 2, height: 28))
        let colGap: CGFloat = 18
        let colW = (w - margin * 2 - colGap) / 2
        let labelW: CGFloat = 108, rowH: CGFloat = 30, rowPitch: CGFloat = 38, gridTop: CGFloat = 56
        for (i, spec) in Self.specs.enumerated() {
            let col = i / 8, r = i % 8
            let x = margin + CGFloat(col) * (colW + colGap)
            let y = gridTop + CGFloat(r) * rowPitch
            drawText(spec.label, labelFont, labelInk, NSRect(x: x, y: y, width: labelW, height: rowH))
            let rect = NSRect(x: x + labelW + 8, y: y, width: colW - labelW - 8, height: rowH)
            if i < bindingRects.count { bindingRects[i] = rect }
            let activeListen = i == listening
            let hovered = i == hoverBinding
            let path = NSBezierPath(roundedRect: rect, xRadius: 5, yRadius: 5)
            (activeListen ? rgb(164, 58, 36) : (hovered ? rgb(62, 50, 44) : rgb(44, 36, 32))).setFill()
            path.fill()
            (activeListen ? rgb(240, 198, 145) : rgb(110, 92, 80)).setStroke()
            path.lineWidth = 1
            path.stroke()
            let title = activeListen ? "Press a key..." : (i < bindings.count && !bindings[i].isEmpty ? bindings[i] : "-")
            drawText(title, buttonFont, ink, rect, .center)
        }
        drawText(hint, hintFont, muted, NSRect(x: margin, y: h - 70, width: w - margin * 2, height: 20))
        let actionY = h - 42, actionH: CGFloat = 30
        defaultsRect = NSRect(x: margin, y: actionY, width: 112, height: actionH)
        saveRect = NSRect(x: w - margin - 106, y: actionY, width: 106, height: actionH)
        cancelRect = NSRect(x: saveRect.minX - 10 - 96, y: actionY, width: 96, height: actionH)
        drawActionButton(defaultsRect, "Defaults", hovered: hoverDefaults, primary: false)
        drawActionButton(cancelRect, "Cancel", hovered: hoverCancel, primary: false)
        drawActionButton(saveRect, "Save", hovered: hoverSave, primary: true)
    }
}

final class KeyBindingsDialog: NSObject, NSWindowDelegate {
    private let panel: NSPanel
    private let bindingsView: KeyBindingsView

    override init() {
        let frame = NSRect(x: 0, y: 0, width: KeyBindingsView.dialogWidth, height: KeyBindingsView.dialogHeight)
        panel = NSPanel(contentRect: frame, styleMask: [.titled, .closable], backing: .buffered, defer: false)
        bindingsView = KeyBindingsView(frame: frame)
        super.init()
        panel.title = "Key Bindings"
        panel.isReleasedWhenClosed = false
        panel.acceptsMouseMovedEvents = true
        panel.delegate = self
        panel.contentView = bindingsView
        bindingsView.onFinish = { [weak self] response in
            guard let self = self else { return }
            NSApp.stopModal(withCode: response)
            self.panel.orderOut(nil)
        }
    }

    func run() -> Bool {
        panel.center()
        panel.makeKeyAndOrderFront(nil)
        _ = panel.makeFirstResponder(bindingsView)
        let response = NSApp.runModal(for: panel)
        panel.orderOut(nil)
        return response == .OK
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        bindingsView.cancelDialog()
        return false
    }
}

final class Letterbox: NSView {
    override func draw(_ dirtyRect: NSRect) {
        NSColor.black.setFill()
        bounds.fill()
    }

    override func resizeSubviews(withOldSize oldSize: NSSize) {
        guard let scene = subviews.first else { return }
        let s = min(bounds.width / 960, bounds.height / 540)
        scene.frame = NSRect(x: (bounds.width - 960 * s) / 2, y: (bounds.height - 540 * s) / 2,
                             width: 960 * s, height: 540 * s)
        scene.setBoundsSize(NSSize(width: 960, height: 540))
    }
}

final class Launcher: NSObject, NSApplicationDelegate, NSWindowDelegate {
    let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 960, height: 540),
                          styleMask: [.titled, .closable, .miniaturizable, .resizable],
                          backing: .buffered, defer: false)
    let view = LauncherView(frame: NSRect(x: 0, y: 0, width: 960, height: 540))
    var launched = false

    func applicationDidFinishLaunching(_ notification: Notification) {
        view.onPlay = { [unowned self] in self.play() }
        if updaterAvailable && view.checkAtStart.index == 1 { view.update(quiet: true) }
        if view.needsRebuild { view.startUpdateBuild() }
        window.title = view.doa1uSelected ? "Dead or Alive 1 Ultimate" : "Dead or Alive 2 Ultimate"
        if let icon = NSImage(contentsOf: root.appendingPathComponent("private/launcher-icon.png")) {
            NSApp.applicationIconImage = icon
        }
        window.delegate = self
        let letterbox = Letterbox(frame: view.frame)
        letterbox.addSubview(view)
        window.contentView = letterbox
        window.contentAspectRatio = view.frame.size
        window.acceptsMouseMovedEvents = true
        window.makeFirstResponder(view)
        window.center()
        window.makeKeyAndOrderFront(nil)
        NSApp.activate(ignoringOtherApps: true)
    }

    func play() {
        guard var latest = readSettings() else {
            let alert = NSAlert()
            alert.alertStyle = .warning
            alert.messageText = "Cannot save settings"
            alert.informativeText = "private/launcher.json could not be read. Fix or remove it before launching so your settings are not lost."
            alert.runModal()
            return
        }
        do {
            try FileManager.default.createDirectory(
                at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            latest.merge(view.chosen(over: latest, forPlay: true)) { $1 }
            let data = try JSONSerialization.data(
                withJSONObject: latest, options: [.prettyPrinted, .sortedKeys])
            try data.write(to: settingsURL, options: .atomic)
        } catch {
            NSAlert(error: error).runModal()
            return
        }
        launched = true
        NSApp.terminate(nil)
    }

    // Settings hold after a plain quit too, so the game plays with them later.
    func keepSettings() {
        guard !launched, var latest = readSettings() else { return }
        latest.merge(view.chosen(over: latest, forPlay: false)) { $1 }
        try? FileManager.default.createDirectory(at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? JSONSerialization.data(withJSONObject: latest, options: [.prettyPrinted, .sortedKeys]).write(to: settingsURL, options: .atomic)
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool { !view.exitBlocked() }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        view.exitBlocked() ? .terminateCancel : .terminateNow
    }

    func windowWillClose(_ notification: Notification) {
        view.stopOptionalPlan()
        keepSettings()
        if !launched { exit(1) }
    }

    func applicationWillTerminate(_ notification: Notification) {
        view.stopOptionalPlan()
        keepSettings()
        exit(launched ? 0 : 1)
    }
}

let app = NSApplication.shared
app.setActivationPolicy(.regular)
// run_game.py shows a failed game here: the launcher has exited by the time the game runs.
if CommandLine.arguments.count > 1 && CommandLine.arguments[1] == "--error-dialog" {
    guard CommandLine.arguments.count == 4 else {
        FileHandle.standardError.write("launcher: --error-dialog needs a title and message\n".data(using: .utf8)!)
        exit(2)
    }
    let alert = NSAlert()
    alert.alertStyle = .critical
    alert.messageText = CommandLine.arguments[2]
    alert.informativeText = CommandLine.arguments[3]
    app.activate(ignoringOtherApps: true)
    alert.runModal()
    exit(0)
}
let launcher = Launcher()
app.delegate = launcher
app.run()
exit(launcher.launched ? 0 : 1)
