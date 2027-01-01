// SPDX-License-Identifier: GPL-3.0-or-later
import AppKit
import SwiftUI

struct Title: Identifiable, Equatable {
    let id: String, name: String, short: String, line: String, year: String
    var app: URL { Library.games.appendingPathComponent(name + ".app") }
    var program: URL { app.appendingPathComponent("Contents/MacOS/" + id) }
    /// What the game itself writes: saves, settings and its log. Named after the app by runtime/main.c.
    var folder: URL { Library.support.appendingPathComponent("Saves/" + name) }
    /// Where Windows players put mods too.
    var mods: URL { Library.files.appendingPathComponent(["civ4": "Civ4/Mods", "warlords": "Civ4/Warlords/Mods", "bts": "Civ4/Beyond the Sword/Mods"][id] ?? "Civ4Colonization/Mods") }
    static let all = [
        Title(id: "civ4", name: "Civilization IV", short: "Civilization IV", line: "Build an empire to stand the test of time.", year: "2005"),
        Title(id: "warlords", name: "Civilization IV Warlords", short: "Warlords", line: "Great generals, vassal states and the age of conquest.", year: "2006"),
        Title(id: "bts", name: "Civilization IV Beyond the Sword", short: "Beyond the Sword", line: "Espionage, corporations and history’s last thousand years.", year: "2007"),
        Title(id: "colonization", name: "Civilization IV Colonization", short: "Colonization", line: "Settle the New World. Then win your independence.", year: "2008")]
}

/// Which games are built, and the launcher's two jobs: building them and running one.
@MainActor final class Library: ObservableObject {
    enum Activity: Equatable { case idle, needsTools, building, playing(String) }
    @Published var activity = Activity.idle { didSet { trace("\(activity)") } }
    @Published var progress = 0.0
    @Published var step = ""
    @Published var problem: String? { didSet { if let problem { trace("problem: \(problem)") } } }
    /// The game that stopped with its graphics add-on on.
    @Published var suspect: Title?
    @Published private(set) var built: Set<String> = []
    @Published private(set) var outdated = false
    @Published private(set) var art: [String: SceneArt] = [:]
    private var worker: Process?, waiting: URL??, buildLog = "", cancelled = false

    nonisolated static let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0].appendingPathComponent("Civ IV for Mac")
    nonisolated static let games = support.appendingPathComponent("Games"), files = support.appendingPathComponent("Files")
    private var resources: URL { Bundle.main.resourceURL! }
    private let disk = FileManager.default

    /// For Launcher/test.sh.
    private func trace(_ text: String) {
        if ProcessInfo.processInfo.environment["CIV_TRACE_LAUNCHER"] != nil { FileHandle.standardError.write(Data("[launcher] \(text)\n".utf8)) }
    }

    var refreshed: () -> Void = {} { didSet { refreshed() } }
    init() { refresh() }

    func refresh() {
        func stamp(_ url: URL) -> String? { (try? String(contentsOf: url, encoding: .utf8))?.trimmingCharacters(in: .whitespacesAndNewlines) }
        let current = stamp(resources.appendingPathComponent("build.txt"))
        built = Set(Title.all.filter { disk.isExecutableFile(atPath: $0.program.path) }.map(\.id))
        outdated = current != nil && Title.all.contains { built.contains($0.id) && stamp($0.app.appendingPathComponent("Contents/Resources/build.txt")) != current }
        art = built.isEmpty ? [:] : SceneArt.load(from: Self.files)
        refreshed()
    }

    /// For pictures of the window (--shot).
    func pretend(built ids: Set<String>, art pictures: [String: SceneArt]) { built = ids; outdated = false; art = pictures }

    var busy: Bool { activity != .idle }
    var canRebuild: Bool { disk.fileExists(atPath: Self.files.appendingPathComponent("DirectX").path) }

    // MARK: Building

    nonisolated static func toolsInstalled() -> Bool {
        func succeeds(_ tool: String, _ arguments: [String]) -> Bool {
            let p = Process()
            p.executableURL = URL(fileURLWithPath: tool); p.arguments = arguments
            p.standardOutput = FileHandle.nullDevice; p.standardError = FileHandle.nullDevice
            guard (try? p.run()) != nil else { return false }
            p.waitUntilExit()
            return p.terminationStatus == 0
        }
        // xcode-select first: the others put up Apple's install dialog when nothing is there.
        return succeeds("/usr/bin/xcode-select", ["-p"]) && succeeds("/usr/bin/xcrun", ["-f", "clang"]) && succeeds("/usr/bin/python3", ["-c", ""])
    }

    /// `installer`: either of GOG's two files. nil builds again from the files unpacked earlier, with the player's own mods.
    func build(from installer: URL?) {
        guard !busy || activity == .needsTools else { return }
        problem = nil; suspect = nil
        if let open = Title.all.first(where: { running($0) != nil }) { problem = "Quit \(open.short) first, then build again."; return }
        let forced = ProcessInfo.processInfo.environment["CIV_TEST_NO_TOOLS"] != nil
        activity = .building; progress = 0; step = "Getting ready"
        Task {
            if await Task.detached(operation: { !forced && Self.toolsInstalled() }).value { start(installer) }
            else { waiting = .some(installer); activity = .needsTools }
        }
    }

    func installTools() {
        let p = Process()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/xcode-select"); p.arguments = ["--install"]
        try? p.run()
        Task {
            while activity == .needsTools {
                try? await Task.sleep(for: .seconds(4))
                if await Task.detached(operation: { Self.toolsInstalled() }).value, activity == .needsTools, let installer = waiting { start(installer) }
            }
        }
    }

    private func start(_ installer: URL?) {
        let p = Process(), pipe = Pipe()
        p.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
        p.arguments = ["-I", "-B", resources.appendingPathComponent("build_game.py").path, resources.path, installer?.path ?? "-", Self.support.path]
        p.standardOutput = pipe; p.standardError = pipe
        buildLog = ""; cancelled = false; progress = 0; step = "Getting ready"; activity = .building; worker = p
        let lines = Lines()
        pipe.fileHandleForReading.readabilityHandler = { handle in
            let data = handle.availableData
            if data.isEmpty { handle.readabilityHandler = nil; return }
            guard let text = lines.add(data) else { return }
            Task { @MainActor in text.split(separator: "\n").forEach { self.read(String($0)) } }
        }
        p.terminationHandler = { done in
            let ok = done.terminationStatus == 0 && done.terminationReason == .exit
            Task { @MainActor in
                try? await Task.sleep(for: .milliseconds(300)) // let the last lines arrive
                self.finished(ok)
            }
        }
        do { try p.run() } catch { problem = "The build couldn’t start: \(error.localizedDescription)"; activity = .idle }
    }

    private func read(_ line: String) {
        buildLog += line + "\n"
        let parts = line.split(separator: " ", maxSplits: 2).map(String.init)
        if line.hasPrefix("P "), parts.count == 3, let percent = Double(parts[1]) {
            withAnimation(.easeOut(duration: 0.4)) { progress = percent / 100 }
            step = parts[2]
        } else if line.hasPrefix("E ") { problem = String(line.dropFirst(2)) }
        else if line.hasPrefix("N ") { problem = String(line.dropFirst(2)) }
    }

    private func finished(_ ok: Bool) {
        worker = nil
        try? disk.createDirectory(at: Self.support, withIntermediateDirectories: true)
        try? buildLog.write(to: Self.support.appendingPathComponent("build.log"), atomically: true, encoding: .utf8)
        if cancelled { problem = nil } else if !ok, problem == nil { problem = "The build stopped unexpectedly." }
        activity = .idle
        refresh()
        if ok { trace("ready") }
    }

    func cancel() {
        if activity == .needsTools { waiting = nil; activity = .idle; return }
        cancelled = true; worker?.terminate()
    }

    /// The games and the unpacked installer. Saves stay, and so do mods the player added, which are in the Trash with the rest.
    func removeAll() {
        for folder in [Self.games, Self.files] where disk.fileExists(atPath: folder.path) {
            do { try disk.trashItem(at: folder, resultingItemURL: nil) } catch { problem = error.localizedDescription }
        }
        refresh()
    }

    // MARK: Playing

    func play(_ title: Title, _ settings: Settings, mod: String? = nil) {
        guard !busy, built.contains(title.id) else { return }
        problem = nil; suspect = nil
        if let open = running(title) { open.activate(); NSApp.terminate(nil); return }
        let p = Process()
        p.executableURL = title.program; p.arguments = mod.map { ["mod=\\" + $0] } ?? []
        var environment = ProcessInfo.processInfo.environment
        environment.merge(settings.environment) { $1 }
        environment["CIV_LAUNCHER"] = Bundle.main.executablePath // opened again with --crashed (runtime/main.c)
        environment["CIV_GAME"] = title.id
        p.environment = environment
        p.standardInput = FileHandle.nullDevice; p.standardOutput = FileHandle.nullDevice; p.standardError = FileHandle.nullDevice
        let began = Date()
        p.terminationHandler = { done in
            let failed = done.terminationReason == .uncaughtSignal || done.terminationStatus >= 70
            Task { @MainActor in self.stopped(title, failed, began) }
        }
        do { try p.run() } catch { problem = "The game couldn’t start: \(error.localizedDescription)"; return }
        worker = p; activity = .playing(title.id)
        NSApp.yieldActivation(toApplicationWithBundleIdentifier: "civ4mac." + title.id)
        NSApp.hide(nil)
        // From here on the game looks after itself. The wait is for one that can't even start.
        Task { try? await Task.sleep(for: .seconds(4)); if activity == .playing(title.id) { leave() } }
    }

    private func leave() { trace("closed"); NSApp.terminate(nil) }

    private func stopped(_ title: Title, _ failed: Bool, _ began: Date) {
        worker = nil
        guard failed else { leave(); return }
        activity = .idle
        NSApp.unhide(nil); NSApp.activate()
        explainCrash(title.id, since: began)
    }

    /// This player's game, if it is open. The launcher closes when a game starts, but can be opened again.
    private func running(_ title: Title) -> NSRunningApplication? {
        NSRunningApplication.runningApplications(withBundleIdentifier: "civ4mac." + title.id)
            .first { $0.bundleURL?.resolvingSymlinksInPath().path == title.app.resolvingSymlinksInPath().path }
    }

    func explainCrash(_ id: String?, since began: Date = .distantPast) {
        guard let title = Title.all.first(where: { $0.id == id }) else { problem = "The game stopped unexpectedly."; return }
        // The next start replaces game.log, so keep this one.
        let log = title.folder.appendingPathComponent("game.log"), kept = title.folder.appendingPathComponent("last-crash.log")
        var reason: String?, addon = false
        if let written = (try? log.resourceValues(forKeys: [.contentModificationDateKey]))?.contentModificationDate, written >= began, let data = try? Data(contentsOf: log) {
            try? data.write(to: kept)
            let lines = String(decoding: data, as: UTF8.self).split(separator: "\n")
            reason = lines.first { $0.contains("[fatal] ") }?.components(separatedBy: "[fatal] ").last; addon = lines.contains { $0.hasSuffix("[addon] on") }
        }
        suspect = addon ? title : nil
        problem = "\(title.short) stopped unexpectedly. The game’s last autosave is under Load Game, Saves, single, auto." + (addon ? " Its graphics add-on was on: if this happens again, try without it." : "") + (reason.map { "\n\($0.prefix(200))" } ?? "")
    }

    func showLogs() { reveal(Self.support) }
    func reveal(_ folder: URL) {
        try? disk.createDirectory(at: folder, withIntermediateDirectories: true)
        NSWorkspace.shared.open(folder)
    }
}

/// Collects output until a line is complete. Only the pipe's own queue uses it.
private final class Lines: @unchecked Sendable {
    private var pending = Data()
    func add(_ data: Data) -> String? {
        pending.append(data)
        guard let end = pending.lastIndex(of: 10) else { return nil }
        let text = String(decoding: pending[..<end], as: UTF8.self)
        pending.removeSubrange(...end)
        return text
    }
}

@MainActor final class Settings: ObservableObject {
    @AppStorage("window") var window = false
    @AppStorage("size") var size = "display"
    @AppStorage("sound") var sound = true
    @AppStorage("game") var game = "bts"

    /// The games draw their text in pixels, so a smaller size means larger text.
    var sizes: [(String, String)] {
        let screen = NSScreen.main, scale = screen?.backingScaleFactor ?? 2
        var room = screen?.frame.size ?? CGSize(width: 1440, height: 900)
        room.height -= screen?.safeAreaInsets.top ?? 0
        if window, let visible = screen?.visibleFrame.size { room = CGSize(width: visible.width, height: visible.height - 28) }
        let list = [(1024, 768), (1280, 800), (1440, 900), (1600, 900), (1680, 1050), (1920, 1080), (1920, 1200), (2560, 1440)]
            .filter { CGFloat($0.0) <= room.width && CGFloat($0.1) <= room.height }.map { ("\($0.0)x\($0.1)", "\($0.0) × \($0.1)") }
        let w = Int(room.width * scale) & ~1, h = Int(room.height * scale) & ~1
        return [("display", window ? "Fills the desktop" : "Fits this display")] + list + (scale > 1 && !window ? [("\(w)x\(h)", "\(w) × \(h), tiny text")] : []) + [("game", "Set in the game’s options")]
    }
    var environment: [String: String] {
        var e = ["CIV_SIZE": sizes.contains { $0.0 == size } ? size : "display"]
        if window { e["CIV_WINDOW"] = "1" }
        if !sound { e["CIV_NOSOUND"] = "1" }
        return e
    }
}
