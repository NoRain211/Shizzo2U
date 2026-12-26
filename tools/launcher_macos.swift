// SPDX-License-Identifier: GPL-3.0-or-later
// macOS launcher: pick resolution, display mode, anti-aliasing, sharpening, ambient occlusion,
// lighting, widescreen, 5.1 surround, hit voices, the free camera, the intro skip, the staff-roll
// dedication card and texture dumping, remember them in private/launcher.json, then exit 0 so
// launcher.sh starts the game. Mirrors tools/launcher.cs, including the GAME page,
// with MSAA up to SDL_GPU's 8x. Adapted from committed DOA3 tools/launcher_macos.swift at ce393e4.
// Keyboard, mouse and GameController pads all work. Exits 1 if the window is closed.
import AppKit
import GameController
import UniformTypeIdentifiers

let root = URL(fileURLWithPath: CommandLine.arguments.count > 1
    ? CommandLine.arguments[1] : FileManager.default.currentDirectoryPath)
let settingsURL = root.appendingPathComponent("private/launcher.json")
let updaterAvailable = FileManager.default.fileExists(atPath: root.appendingPathComponent("VERSION").path)
let doa3CostumesImporter = root.appendingPathComponent("tools/import_doa3_costumes.py").path
let doa3CostumesAvailable = FileManager.default.fileExists(atPath: doa3CostumesImporter)
let doa4CostumesImporter = root.appendingPathComponent("tools/import_doa4_costumes.py").path
let doa4CostumesAvailable = FileManager.default.fileExists(atPath: doa4CostumesImporter)
let importDiscExtras: String = {
    var extras: [String] = []
    if doa3CostumesAvailable { extras.append("DOA3 costumes") }
    if doa4CostumesAvailable { extras.append("DOA4 costumes") }
    extras.append("DOA4 hit voices")
    extras.append("DOAXBV swimsuits")
    return extras.joined(separator: ", ")
}()
let jukeboxPageInfo = "Import soundtracks from other discs, plus " + importDiscExtras

let heights = [480, 720, 1080, 1440, 2160]
let samples = [1, 2, 4, 8]
let screens = ["4:3", "16:9", "16:10", "21:9", "32:9"]
let sharpens = ["off", "low", "medium", "high"]
let dumps = ["off", "png", "dds"]
let displayModes = ["windowed", "borderless", "fullscreen"]
let fpsValues = [60, 120, 180, 240]
// The swimsuit switch builds DOAXBV swimsuits from the player's own DOAXBV
// disc: an .iso image or the extracted folder, remembered in
// private/doaxbv-path.txt.
let doaxbvPathURL = root.appendingPathComponent("private/doaxbv-path.txt")
var doaxbvPath: String = (try? String(contentsOf: doaxbvPathURL, encoding: .utf8))?
    .components(separatedBy: .newlines).first?.trimmingCharacters(in: .whitespaces) ?? ""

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
func isBuilt() -> Bool {
    FileManager.default.fileExists(atPath: root.appendingPathComponent("build/recomp-program/recomp_program_runner").path)
}
func installedVersion() -> String? {
    let url = root.appendingPathComponent("VERSION")
    guard let text = try? String(contentsOf: url, encoding: .utf8) else { return nil }
    let trimmed = text.trimmingCharacters(in: .whitespacesAndNewlines)
    return trimmed.isEmpty ? nil : trimmed
}
// Matches rebuild_after_update() in tools/run_game.py: true when a release ZIP's VERSION
// differs from private/program/receipt.json's version.
func needsUpdateRebuild() -> Bool {
    guard let version = installedVersion() else { return false }
    let receiptURL = root.appendingPathComponent("private/program/receipt.json")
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

func intSetting(_ key: String, _ fallback: Int) -> Int {
    (settings[key] as? NSNumber)?.intValue ?? fallback
}
func boolSetting(_ key: String, _ fallback: Bool) -> Bool {
    (settings[key] as? NSNumber)?.boolValue ?? fallback
}
func stringSetting(_ key: String, _ fallback: String) -> String {
    settings[key] as? String ?? fallback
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

// A setting with its choices, or an action row when action != nil.
final class Row {
    let label: String
    var info: String
    var names: [String]
    var index: Int
    let defaultIndex: Int
    var section: String?
    var isToggle: Bool
    var action: (() -> Void)?
    init(_ label: String, _ info: String, _ names: [String], _ index: Int, defaultIndex: Int = 0,
         isToggle: Bool = false, section: String? = nil) {
        self.label = label; self.info = info; self.names = names
        self.index = max(0, index); self.defaultIndex = max(0, defaultIndex)
        self.isToggle = isToggle; self.section = section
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
    static let gamePage = 0, videoPage = 1, jukeboxPage = 4, updatePage = 5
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
    let surround = Row("Output", "5.1 plays the game's native surround mix", ["Stereo", "5.1"],
                       boolSetting("surround", false) ? 1 : 0, defaultIndex: 0, section: "Sound")
    let hitVoices: Row = {
        let on = boolSetting("hitVoices", true)
        let vol = stringSetting("hitVoiceVolume", "normal")
        let idx = !on ? 0 : vol == "quiet" ? 1 : vol == "loud" ? 3 : 2
        return Row("Hit Voices", "Imported DOA4 hit grunts and KO voices in offline fights",
                   ["Off", "Quiet", "Normal", "Loud"], idx, defaultIndex: 2, section: "DOA4 Hit Voices")
    }()
    let musicFolder = Row("Music Folder", "Open user_music for MP3, WAV and FLAC songs; they appear in the Jukebox as USER",
                          ["Open"], 0, defaultIndex: 0, section: "User Music")
    let intro = Row("Intro Movies", "Skip jumps straight to the title screen at boot", ["Play", "Skip"],
                    boolSetting("skipIntro", false) ? 1 : 0, defaultIndex: 0, section: "Experience")
    let playRow = Row("Start Game", "Saves your settings and launches the game (F5 or Cmd+Return from any page)", ["Launch"], 0)
    let christieRow = Row("Import DOA3 Christie", "Choose your Dead or Alive 3 ISO (Japan or Europe), plus an optional DOA4 ISO for slope throws",
                          ["Choose ISO"], 0)
    let chooseGame = Row("Disc 2 ISO", "", ["Choose ISO"], 0)
    let importDiscRow = Row("Import Disc", "Choose or drop a DOA3, DOA4, DOAXBV ISO or DOA Dimensions .cci to import music; also adds " +
                            importDiscExtras,
                            ["Choose ISO"], 0, defaultIndex: 0, section: "Custom Soundtracks")
    let updateRow = Row("Release Check", updaterAvailable ? "Choose Check to look for a newer release"
                        : "Updates are for the release ZIP; this is a source checkout", ["Check"], 0, section: "Release Updates")
    let checkAtStart = Row("Check at Startup", "Looks for a newer release automatically when the launcher opens", ["Off", "On"],
                           boolSetting("checkUpdates", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let unlock = Row("Unlocks", "Earn offers only profile-earned items; Everything never overwrites your save",
                     ["Everything", "Earn"], boolSetting("unlockAll", true) ? 0 : 1, defaultIndex: 0)
    let freeCamera = Row("Free Camera", "Press F1 or click the right stick to fly the camera and take screenshots", ["Off", "On"],
                         boolSetting("freeCamera", false) ? 1 : 0, defaultIndex: 0, isToggle: true, section: "Tools")
    let swimsuits = Row("Swimsuits", "In a fight, click L3: LB / LT P1, RB / RT P2, X / B favorite; built from your DOAXBV disc",
                        ["Off", "On"], boolSetting("swimsuits", true) ? 1 : 0, defaultIndex: 1, isToggle: true)
    let startFavorite = Row("Start In Favorite", "Each fighter starts in her first favorite swimsuit (L3 + X / B)",
                            ["Off", "On"], boolSetting("swimsuit_start_favorite", false) ? 1 : 0, defaultIndex: 0, isToggle: true)
    let disc = Row("DOAXBV Disc", "", ["Choose Disc"], 0)
    let cpuCostumes = Row("CPU Costumes", "Random dresses CPU opponents in any unlocked costume; offline only", ["Default", "Random"],
                          boolSetting("randomCpuCostumes", false) ? 1 : 0, defaultIndex: 0)
    let dedication = Row("Dedication Card", "Tomonobu Itagaki memorial card before the Story Mode credits", ["Show", "Hide"],
                         boolSetting("dedicationCard", true) ? 0 : 1, defaultIndex: 0)
    let textureDump = Row("Texture Dump", "Writes each texture once to textures/dumps for editing; may stutter while writing",
                          ["Off", "PNG", "DDS"], dumps.firstIndex(of: stringSetting("textureDump", "off")) ?? 0, defaultIndex: 0)
    let keyboardPort = Row("Keyboard Player", "Which player port the keyboard controls when a controller is also plugged in",
                           ["P1", "P2", "P3", "P4"], { let port = intSetting("keyboardPort", 0); return (0...3).contains(port) ? port : 0 }(),
                           defaultIndex: 0, section: "Controls")

    lazy var pages: [Page] = [
        Page(name: "Game", info: "Starts the game, or builds it from your own Disc 2 ISO",
             rows: [playRow, chooseGame], hasDefaults: false),
        Page(name: "Video", info: "Display, frame rate, anti-aliasing, post-processing, and aspect ratio settings",
             rows: [resolution, displayMode, screen, fps, msaa, smaa, sharpen, ao, lighting], hasDefaults: true),
        Page(name: "Audio", info: "Surround output, DOA4 hit voice volume, and the user_music folder",
             rows: [surround, hitVoices, musicFolder], hasDefaults: true),
        Page(name: "Gameplay", info: "Boot behavior, unlocks, costumes, swimsuits, free camera, texture dumping, and keyboard port",
             rows: [intro, unlock, cpuCostumes, dedication, freeCamera, swimsuits, startFavorite, disc, textureDump, keyboardPort, christieRow], hasDefaults: true),
        Page(name: "Jukebox", info: jukeboxPageInfo,
             rows: [importDiscRow], hasDefaults: false),
        Page(name: "Updates", info: updaterAvailable ? "Checks GitHub for a newer release and installs it"
             : "Updates are for the release ZIP; this is a source checkout",
             rows: [updateRow, checkAtStart], hasDefaults: true),
    ]

    var tab = LauncherView.gamePage, row = isBuilt() ? 0 : 1, inPage = true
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

    enum TaskKind { case build, christie, soundtrack }
    var buildProcess: Process?
    var taskKind: TaskKind = .build
    var optionalPlanProcess: Process?
    var optionalPlanToken = 0
    var buildTimer: Timer?
    var buildStart = Date()
    var stopDeadline = Date.distantPast
    var pending: String?
    var updating = false, installing = false, planningOptional = false
    var voiceReceiptBeforeBuild: String?
    var hitVoicesAtBuildStart = 0
    var hitVoicesEditedDuringTask = false
    let voiceReceiptURL = root.appendingPathComponent("private/doa4-voice-all/.import-complete")

    func readVoiceReceiptStamp() -> String? {
        guard let attrs = try? FileManager.default.attributesOfItem(atPath: voiceReceiptURL.path),
              let mtime = attrs[.modificationDate] as? Date,
              let text = try? String(contentsOf: voiceReceiptURL, encoding: .utf8) else { return nil }
        return "\(mtime.timeIntervalSince1970):\(text)"
    }
    var tabs: [NSRect] = []
    var built = isBuilt()
    var needsRebuild = isBuilt() && needsUpdateRebuild()
    var updateBuild = false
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
        playRow.action = { [weak self] in self?.startGame() }
        christieRow.action = { [weak self] in self?.chooseChristie() }
        chooseGame.action = { [weak self] in self?.chooseGameDisc() }
        disc.action = { [weak self] in self?.chooseDisc() }
        musicFolder.action = { [weak self] in
            guard let self = self else { return }
            let folder = root.appendingPathComponent("user_music", isDirectory: true)
            try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
            NSWorkspace.shared.open(folder)
        }
        showGame()
        showDisc()
        registerForDraggedTypes([.fileURL])
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .mouseEnteredAndExited, .activeInKeyWindow, .inVisibleRect], owner: self, userInfo: nil))
        padTimer = Timer.scheduledTimer(withTimeInterval: 1.0 / 60.0, repeats: true) { [weak self] _ in self?.pollGamepads() }
    }
    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    var rows: [Row] { pages[tab].rows }
    var hasTaskBar: Bool { buildProcess != nil || installing || planningOptional }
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
            "height": heights[resolution.index],
            "displayMode": displayModes[displayMode.index],
            "msaa": samples[msaa.index],
            "smaa": smaa.index == 1,
            "sharpen": sharpens[sharpen.index],
            "ambientOcclusion": ao.index == 1,
            "lighting": lighting.index == 1 ? "per-pixel" : "original",
            "fps": fpsValues[fps.index],
            "skipIntro": intro.index == 1,
            "surround": surround.index == 1,
            "hitVoices": hitVoices.index != 0,
            "checkUpdates": checkAtStart.index == 1,
            "unlockAll": unlock.index == 0,
            "freeCamera": freeCamera.index == 1,
            "randomCpuCostumes": cpuCostumes.index == 1,
            "swimsuits": swimsuits.index == 1,
            "swimsuit_start_favorite": startFavorite.index == 1,
            "dedicationCard": dedication.index == 0,
            "textureDump": dumps[textureDump.index],
            "keyboardPort": keyboardPort.index,
        ]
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

    func showDisc() {
        disc.info = doaxbvPath.isEmpty ? "No DOAXBV disc chosen; choose its .iso or folder"
            : "Disc: " + (doaxbvPath as NSString).lastPathComponent
    }

    func chooseDisc() {
        guard !hasTaskBar else { notice = "Wait for the current task to finish"; return }
        let panel = NSOpenPanel()
        panel.message = "Choose your DOAXBV disc image (.iso) or its extracted folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let url = panel.url else { return }
        let chosen = url.path
        do {
            try FileManager.default.createDirectory(at: doaxbvPathURL.deletingLastPathComponent(), withIntermediateDirectories: true)
            try (chosen + "\n").write(to: doaxbvPathURL, atomically: true, encoding: .utf8)
            doaxbvPath = chosen
            showDisc()
        } catch {
            notice = "Could not save DOAXBV disc path: \(error.localizedDescription)"
        }
    }

    func showGame() {
        chooseGame.info = gameSource.isEmpty ? "No Disc 2 chosen; choose its .iso/.xiso, or drop it here"
            : "Disc: " + (gameSource as NSString).lastPathComponent
        if updateBuild {
            pages[LauncherView.gamePage].info = "Rebuilding after update to \(installedVersion() ?? "the new version")..."
        } else if needsRebuild {
            pages[LauncherView.gamePage].info = "Updated to \(installedVersion() ?? "a new version"). Choose Start Game to rebuild"
        } else {
            pages[LauncherView.gamePage].info = "Starts the game, or builds it from your own Disc 2 ISO"
        }
    }

    func clearTransient() {
        notice = nil
        if Date() >= resetArmedUntil { resetArmedPage = -1 }
    }

    func chooseGameDisc() {
        if buildProcess != nil || installing || planningOptional { notice = "Wait for the current task to finish"; return }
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

    func chooseChristie() {
        guard built else { notice = "Build the game first, then import Christie"; return }
        guard !hasTaskBar else { notice = "Wait for the current task to finish"; return }
        guard let doa3 = chooseISO("Import Christie from your Dead or Alive 3 ISO (Japan or Europe)") else { return }
        let prompt = NSAlert()
        prompt.messageText = "Also choose a Dead or Alive 4 ISO to add Christie's slope throws?"
        prompt.informativeText = "Choose No to import from DOA3 only."
        prompt.addButton(withTitle: "Yes")
        prompt.addButton(withTitle: "No")
        prompt.addButton(withTitle: "Cancel")
        var args = [root.appendingPathComponent("tools/import_christie.py").path, doa3]
        switch prompt.runModal() {
        case .alertFirstButtonReturn:
            guard let doa4 = chooseISO("Choose your Dead or Alive 4 ISO for Christie's slope throws") else { return }
            args += ["--doa4", doa4]
        case .alertSecondButtonReturn: break
        default: return
        }
        let venv = root.appendingPathComponent("private/venv/bin/python3").path
        let python = FileManager.default.isExecutableFile(atPath: venv) ? venv : "python3"
        startTask("/usr/bin/env", [python] + args, kind: .christie)
    }

    func chooseImportDisc() {
        guard !hasTaskBar else { notice = "Wait for the current task to finish"; return }
        let panel = NSOpenPanel()
        panel.message = "Choose a Dead or Alive 3, 4, Xtreme Beach Volleyball or Dimensions disc image or extracted folder"
        panel.canChooseFiles = true
        panel.canChooseDirectories = true
        panel.allowsMultipleSelection = false
        guard panel.runModal() == .OK, let path = panel.url?.path else { return }
        detectAndImportDisc(path, fallbackToBuild: false)
    }

    func detectAndImportDisc(_ path: String, fallbackToBuild: Bool) {
        guard buildProcess == nil, !planningOptional else { notice = "Wait for the current task to finish"; return }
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
            case "doa3", "doa4", "doaxbv", "doad":
                self.startDiscImport(path)
            case "doa2u" where fallbackToBuild:
                self.useGame(path)
            default:
                if isCardImageExtension(path) {
                    self.notice = "Choose a decrypted Dead or Alive Dimensions .cci or .3ds image to import."
                } else if fallbackToBuild {
                    self.notice = "\(name) is not Disc 2 or a Dead or Alive 3, 4, Xtreme Beach Volleyball or Dimensions disc."
                } else {
                    self.notice = "Choose a Dead or Alive 3, 4, Xtreme Beach Volleyball or Dimensions disc to import."
                }
            }
        }
    }

    func startDiscImport(_ path: String) {
        tab = LauncherView.jukeboxPage
        inPage = true
        row = 0
        scrollPx = 0
        let venv = root.appendingPathComponent("private/venv/bin/python3").path
        let python = FileManager.default.isExecutableFile(atPath: venv) ? venv : "python3"
        startTask("/usr/bin/env", [python, root.appendingPathComponent("tools/import_soundtrack.py").path, path],
                  kind: .soundtrack)
    }

    func useGame(_ path: String) {
        guard buildProcess == nil, !planningOptional else { notice = "Wait for the current task to finish"; return }
        guard !installing else { notice = "Wait for the update to finish"; return }
        var isDirectory: ObjCBool = false
        guard FileManager.default.fileExists(atPath: path, isDirectory: &isDirectory), !isDirectory.boolValue,
              isIsoExtension(path) else {
            notice = "Choose your Disc 2 .iso or .xiso image"
            tab = LauncherView.gamePage
            inPage = true
            row = 1
            scrollPx = 0
            return
        }
        gameSource = path
        settings["game_source"] = path
        showGame()
        tab = LauncherView.gamePage
        inPage = true
        row = 1
        scrollPx = 0
        startBuild()
    }

    override func draggingEntered(_ sender: NSDraggingInfo) -> NSDragOperation { .copy }
    override func performDragOperation(_ sender: NSDraggingInfo) -> Bool {
        let urls = sender.draggingPasteboard.readObjects(forClasses: [NSURL.self],
                                                         options: [.urlReadingFileURLsOnly: true]) as? [URL]
        guard let url = urls?.first else { return false }
        detectAndImportDisc(url.path, fallbackToBuild: true)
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
        notice = kind == .christie ? "Christie import cancelled" : kind == .soundtrack ? "Disc import cancelled" : "Build cancelled"
        if kind == .soundtrack { syncSavedDiscSources() }
        needsDisplay = true
    }

    func syncSavedDiscSources() {
        guard let data = try? Data(contentsOf: settingsURL),
              let latest = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else { return }
        for key in ["doa3_source", "doa4_source", "doaxbv_source", "doad_source"] {
            settings[key] = latest[key]
        }
    }

    func reloadDoaxbvPath() {
        if let text = try? String(contentsOf: doaxbvPathURL, encoding: .utf8),
           let first = text.components(separatedBy: .newlines).first {
            doaxbvPath = first.trimmingCharacters(in: .whitespaces)
        }
        showDisc()
    }

    func startBuild() {
        guard buildProcess == nil, !planningOptional else { return }
        if installing { notice = "Wait for the update to finish"; return }
        if gameSource.isEmpty { notice = "Choose your Disc 2 ISO first"; return }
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
        for i in items.indices {
            if items[i].imported || items[i].found != nil { continue }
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
        }
        updateBuild = false
        showGame()
        startTask("/bin/bash", args, kind: .build)
    }

    func startUpdateBuild() {
        guard buildProcess == nil, !planningOptional, !installing else { return }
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
        let logURL = kind == .christie ? root.appendingPathComponent("private/christie-import.log")
            : kind == .soundtrack ? root.appendingPathComponent("private/import.log")
            : buildLogURL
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
            notice = (kind == .christie ? "Cannot start Christie import: "
                : kind == .soundtrack ? "Cannot start import: "
                : "Cannot start the build: ") + error.localizedDescription
            return
        }
        taskKind = kind
        hitVoicesEditedDuringTask = false
        if kind == .build {
            voiceReceiptBeforeBuild = readVoiceReceiptStamp()
            hitVoicesAtBuildStart = hitVoices.index
        }
        buildProcess = process
        stopDeadline = .distantPast
        buildStart = Date()
        if kind != .build {
            taskProgress = kind == .christie ? "Importing Christie..." : "Importing disc..."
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
        if kind == .christie {
            notice = exited && status == 0
                ? "Christie imported. Pick her at the end of the second row on Character Select"
                : "Christie import failed; see private/christie-import.log"
            needsDisplay = true
            return
        }
        if kind == .soundtrack {
            syncSavedDiscSources()
            reloadDoaxbvPath()
            if exited && status == 0 {
                let logURL = root.appendingPathComponent("private/import.log")
                let tail = logTail(logURL)
                let logText = (try? String(contentsOf: logURL, encoding: .utf8)) ?? ""
                let lines = logText.split(whereSeparator: \.isNewline)
                    .map { String($0).trimmingCharacters(in: .whitespaces) }
                let voicesImported = logText.contains("DOA4 hit voices imported.")
                var voiceSaveNotice: String?
                if voicesImported && hitVoices.index == 0 {
                    if !hitVoicesEditedDuringTask {
                        hitVoices.index = hitVoices.defaultIndex
                    } else if var latest = readSettings() {
                        latest["hitVoices"] = false
                        do {
                            try FileManager.default.createDirectory(at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
                            let data = try JSONSerialization.data(withJSONObject: latest, options: [.prettyPrinted, .sortedKeys])
                            try data.write(to: settingsURL, options: .atomic)
                        } catch {
                            voiceSaveNotice = "Could not save Hit Voices Off: \(error.localizedDescription)"
                        }
                    } else {
                        voiceSaveNotice = "Could not read private/launcher.json to save Hit Voices Off"
                    }
                }
                let doa4Status = lines.last(where: {
                    $0.hasPrefix("DOA4 soundtrack imported; restart the game") ||
                    $0.hasPrefix("DOA4 soundtrack imported; build the game")
                })
                if logText.contains("Warning: DOA3 costumes") {
                    notice = "Soundtrack imported, but DOA3 costumes failed; see private/import.log"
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
                } else if tail.hasPrefix("DOA3 soundtrack") {
                    notice = tail
                } else if let doa4Status = doa4Status {
                    notice = doa4Status
                } else {
                    var extras: [String] = []
                    if voicesImported { extras.append("hit voices") }
                    if logText.contains("DOA4 costumes imported.") { extras.append("costumes") }
                    if logText.contains("Christie DOA4 slope throws imported.") { extras.append("slope throws") }
                    notice = extras.isEmpty
                        ? "Soundtrack imported. Open the Jukebox in-game to play it"
                        : "DOA4 soundtrack imported with " + extras.joined(separator: ", ") + ". Open the Jukebox in-game to play it"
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
        built = isBuilt()
        needsRebuild = built && ((exited && status == 0) ? needsUpdateRebuild() : (needsRebuild || needsUpdateRebuild()))
        showGame()
        reloadDoaxbvPath()
        var buildNotice = "Build complete. Choose Play (or press F5) to start"
        if exited && status == 0 {
            if let data = try? Data(contentsOf: settingsURL),
               var latest = try? JSONSerialization.jsonObject(with: data) as? [String: Any] {
                for key in ["doa3_source", "doa4_source", "doaxbv_source", "doad_source"] {
                    if let val = latest[key] { settings[key] = val }
                }
                let voiceReceiptAfter = readVoiceReceiptStamp()
                if let after = voiceReceiptAfter,
                    after != voiceReceiptBeforeBuild,
                    hitVoicesAtBuildStart == 0,
                    hitVoices.index == 0,
                    (latest["hitVoices"] as? Bool) == true {
                    if !hitVoicesEditedDuringTask {
                        let vol = latest["hitVoiceVolume"] as? String ?? "normal"
                        hitVoices.index = vol == "quiet" ? 1 : vol == "loud" ? 3 : hitVoices.defaultIndex
                    } else {
                        latest["hitVoices"] = false
                        do {
                            try FileManager.default.createDirectory(at: settingsURL.deletingLastPathComponent(), withIntermediateDirectories: true)
                            let outData = try JSONSerialization.data(withJSONObject: latest, options: [.prettyPrinted, .sortedKeys])
                            try outData.write(to: settingsURL, options: .atomic)
                        } catch {
                            buildNotice = "Build complete, but could not save Hit Voices Off: \(error.localizedDescription)"
                        }
                    }
                }
            }
            notice = buildNotice
            if tab == LauncherView.gamePage { inPage = true; row = 0; scrollPx = 0 }
        } else {
            let tail = logTail()
            let base = tail.hasPrefix("Build failed") ? tail : "Build failed: " + tail
            notice = base + " (see private/build.log)"
            if tab == LauncherView.gamePage { inPage = true; row = 1; scrollPx = 0 }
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
        notice = taskKind == .christie ? "Quit again or click Cancel to stop importing Christie"
            : taskKind == .soundtrack ? "Quit again to stop the import"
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
        if planningOptional {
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
                self.needsRebuild = self.built && (self.needsRebuild || needsUpdateRebuild())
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
        if buildProcess != nil || planningOptional {
            tab = LauncherView.gamePage; inPage = true; row = 1; scrollPx = 0
            notice = "Wait for the current task to finish"
            return
        }
        if !built {
            tab = LauncherView.gamePage; inPage = true; row = 1; scrollPx = 0
            notice = "Choose or drop your Disc 2 ISO to build the game"
            return
        }
        if needsRebuild || needsUpdateRebuild() {
            needsRebuild = true
            startUpdateBuild()
            return
        }
        onPlay()
    }

    func pressPrimaryCta() {
        if waitForInstall() { return }
        if buildProcess != nil || planningOptional { notice = "Wait for the current task to finish"; return }
        if built { startGame(); return }
        tab = LauncherView.gamePage; inPage = true; row = 1; scrollPx = 0
        chooseGameDisc()
    }

    func switchPage(_ delta: Int) {
        tab = wrapIndex(tab + delta, pages.count)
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
        case 53: back(canClose: true) // Esc
        case 51: back(canClose: false) // Backspace never quits the window
        default: super.keyDown(with: event); return
        }
        needsDisplay = true
    }

    func hitTab(_ p: NSPoint) -> Int { tabs.firstIndex { $0.contains(p) } ?? -1 }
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

        let brand = "DEAD OR ALIVE 2 ULTIMATE"
        let brandW = width(brand, smallFont)
        text(brand, smallFont, inkSoft, NSRect(x: 18, y: 0, width: brandW + 4, height: topH))
        let dotX = 18 + brandW + 14
        (pending != nil || needsRebuild || updateBuild || !built ? gold : readyDot).setFill()
        NSBezierPath(ovalIn: NSRect(x: dotX, y: topH / 2 - 3.5, width: 7, height: 7)).fill()
        let statusLabel = updateBuild ? "Rebuilding..." : needsRebuild ? "Rebuild needed" : pending != nil ? "Update available" : (built ? "Ready to play" : "Not built yet")
        text(statusLabel, metaFont, muted, NSRect(x: dotX + 12, y: 0, width: 220, height: topH))

        // Left navigation items.
        var ny = topH + 16
        tabs = pages.enumerated().map { m, p in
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
        let canPlay = built && !needsRebuild && !building && !installing
        let primaryGold = canPlay || ((!built || needsRebuild) && !building && !installing)
        let playPath = NSBezierPath(roundedRect: playRect, xRadius: 8, yRadius: 8)
        (primaryGold ? (hoverPlay ? goldHover : gold) : (hoverPlay ? rgb(255, 255, 255, 28) : rgb(255, 255, 255, 16))).setFill()
        playPath.fill()
        if !primaryGold { rgb(255, 255, 255, 36).setStroke(); playPath.lineWidth = 1; playPath.stroke() }
        let ctaLabel = (buildProcess != nil && taskKind != .build) ? "Working..."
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
            let logoRight = hero.maxX - 22, two = width("2", bigFont)
            text("2", bigFont, chrome, NSRect(x: hero.minX, y: hero.minY + 14, width: logoRight - hero.minX, height: 58), .right, shadow: true, oblique: 0.2)
            text("DEAD OR ALIVE", logoFont, chrome, NSRect(x: hero.minX, y: hero.minY + 28, width: logoRight - hero.minX - two - 6, height: 36), .right, shadow: true, oblique: 0.2)
            text("ULTIMATE", ultimateFont, chrome, NSRect(x: hero.minX, y: hero.minY + 66, width: logoRight - hero.minX - 4, height: 24), .right, shadow: true)
            let heroTitle = built ? "Ready to Fight" : "Build Required"
            let summary = "\(resolution.names[resolution.index])  \u{00B7}  \(displayMode.names[displayMode.index])  \u{00B7}  \(screen.names[screen.index])  \u{00B7}  \(surround.names[surround.index])"
            text(heroTitle, titleFont, ink, NSRect(x: hero.minX + 20, y: hero.maxY - 56, width: hero.width - 40, height: 26))
            text(built ? summary : chooseGame.info, metaFont, inkSoft, NSRect(x: hero.minX + 20, y: hero.maxY - 28, width: hero.width - 40, height: 20))
            NSGraphicsContext.restoreGraphicsState()
            rgb(255, 255, 255, 28).setStroke()
            heroPath.lineWidth = 1
            heroPath.stroke()
        } else {
            let headTextW = page.hasDefaults ? contentW - 140 : contentW
            text(page.name, titleFont, ink, NSRect(x: contentX, y: headerY - 2, width: headTextW, height: 26))
            text(page.info, metaFont, muted, NSRect(x: contentX, y: headerY + 25, width: headTextW, height: 18))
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
                text(on ? "On" : "Off", metaFont, on ? gold : muted, NSRect(x: track.minX - 46, y: rr.minY, width: 38, height: rr.height), .right)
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
        let info = notice ?? (inPage && infoRow >= 0 && infoRow < rows.count ? rows[infoRow].info : page.info)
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
        window.title = "Dead or Alive 2 Ultimate"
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
let launcher = Launcher()
app.delegate = launcher
app.run()
exit(launcher.launched ? 0 : 1)
