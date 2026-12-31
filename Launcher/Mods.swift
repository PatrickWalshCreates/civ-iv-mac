// SPDX-License-Identifier: GPL-3.0-or-later
// The Mods page. Each game has its own Mods folder, as on Windows, and plays one mod at a time: the choice is kept for each game and
// goes to it as mod=\Name. A mod with its own game library (Assets/CvGameCoreDLL.dll) must be built in first; build_game.py writes down
// which ones are, in the game's mods.txt.
import AppKit
import CryptoKit
import SwiftUI

struct Mod: Identifiable, Equatable {
    enum State { case ready, build, never }                 // never: its library can't be translated
    var id: String { name }
    let name: String, own: Bool                             // own: came with the game
    var library = false, state = State.ready
}

/// What the disk says about mods; nothing here touches the window, so it can run in the background.
enum ModFiles {
    static let disk = FileManager.default
    struct Failure: LocalizedError { let text: String; init(_ text: String) { self.text = text }; var errorDescription: String? { text } }
    /// The mods that the installer brings.
    static let own: [String: Set<String>] = [
        "civ4": ["American Revolution", "Desert War", "Greek World", "Tutorial"],
        "warlords": ["Alexander the Great", "Barbarian", "Barebones Mod", "Chinese Unification", "Default Values", "Genghis Khan", "Omens", "Peloponnesian War", "Rise of Rome", "Vikings"],
        "bts": ["Afterworld", "Broken Star", "Charlemagne", "Crossroads of the World", "Defense", "FfH Age of Ice", "Final Frontier", "Gods of Old", "MesoAmerica", "Next War", "Rhye's and Fall of Civilization", "The Road to War"]]

    static func list(_ folder: URL) -> [URL] {
        ((try? disk.contentsOfDirectory(at: folder, includingPropertiesForKeys: [.isDirectoryKey], options: .skipsHiddenFiles)) ?? []).filter { $0.lastPathComponent != "__MACOSX" }.sorted { $0.lastPathComponent.localizedStandardCompare($1.lastPathComponent) == .orderedAscending }
    }
    static func isFolder(_ url: URL) -> Bool { (try? url.resourceValues(forKeys: [.isDirectoryKey]))?.isDirectory == true }
    static func child(_ folder: URL, _ name: String) -> URL? { list(folder).first { $0.lastPathComponent.lowercased() == name } }
    static func library(of mod: URL) -> URL? { child(mod, "assets").flatMap { child($0, "cvgamecoredll.dll") } }

    static func scan(_ title: Title) -> [Mod] {
        var marks: [String: String] = [:]
        for line in ((try? String(contentsOf: title.app.appendingPathComponent("Contents/Resources/mods.txt"), encoding: .utf8)) ?? "").split(separator: "\n") {
            let p = line.split(separator: "\t").map(String.init); if p.count == 3 { marks[p[2]] = p[0] + p[1] }
        }
        return list(title.mods).filter(isFolder).map { folder in
            let name = folder.lastPathComponent; var mod = Mod(name: name, own: own[title.id]?.contains(name) == true)
            guard let library = library(of: folder), let data = try? Data(contentsOf: library, options: .mappedIfSafe) else { return mod }
            let hash = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
            mod.library = true; mod.state = marks[name] == hash + "yes" ? .ready : marks[name] == hash + "no" ? .never : .build
            return mod
        }
    }

    static func title(_ file: URL) -> String { (isFolder(file) ? file : file.deletingPathExtension()).lastPathComponent }
    static func unpack(_ archive: URL, to folder: URL) throws {
        try disk.createDirectory(at: folder, withIntermediateDirectories: true)
        if isFolder(archive) { try disk.copyItem(at: archive, to: folder.appendingPathComponent(archive.lastPathComponent)) } else {
            let p = Process(), errors = Pipe()
            p.executableURL = URL(fileURLWithPath: "/usr/bin/bsdtar"); p.arguments = ["-xf", archive.path, "-C", folder.path, "--no-same-owner", "--no-same-permissions"]
            p.standardInput = FileHandle.nullDevice; p.standardOutput = FileHandle.nullDevice; p.standardError = errors
            try p.run(); _ = errors.fileHandleForReading.readDataToEndOfFile(); p.waitUntilExit()
            guard p.terminationStatus == 0 else {
                // some .exe files are archives and were unpacked just now; the others only Windows can run
                if ["exe", "msi"].contains(archive.pathExtension.lowercased()) { throw Failure("“\(archive.lastPathComponent)” is a Windows installer, which can’t run here. Look for a zip or 7z of the mod, or install it on a Windows PC and drop the mod’s own folder here.") }
                throw Failure("“\(archive.lastPathComponent)” can’t be unpacked: it is damaged, has a password, or isn’t an archive.")
            }
        }
        // A mod has no use for links, and one could lead out of its folder.
        for case let url as URL in disk.enumerator(at: folder, includingPropertiesForKeys: [.isSymbolicLinkKey]) ?? .init() where (try? url.resourceValues(forKeys: [.isSymbolicLinkKey]))?.isSymbolicLink == true { try? disk.removeItem(at: url) }
    }
    /// The mods in an unpacked archive: the highest folders that hold an Assets folder.
    static func mods(in folder: URL, _ depth: Int = 0) -> [URL] {
        if let assets = child(folder, "assets"), isFolder(assets) { return [folder] }
        return depth < 6 ? list(folder).filter(isFolder).flatMap { mods(in: $0, depth + 1) } : []
    }
    /// The game that the archive itself names with its folders, as in "Beyond the Sword/Mods/…".
    static func game(of mod: URL, in folder: URL) -> String? {
        let above = mod.deletingLastPathComponent().pathComponents.dropFirst(folder.pathComponents.count).map { $0.lowercased() }
        return above.contains("beyond the sword") ? "bts" : above.contains("warlords") ? "warlords" : nil
    }
    static func merge(_ from: URL, into to: URL) throws {
        try disk.createDirectory(at: to, withIntermediateDirectories: true)
        for item in list(from) {
            let target = child(to, item.lastPathComponent.lowercased()) ?? to.appendingPathComponent(item.lastPathComponent)     // Windows doesn't tell Assets from assets
            if isFolder(item) { try merge(item, into: target) } else { if disk.fileExists(atPath: target.path) { try disk.removeItem(at: target) }; try disk.moveItem(at: item, to: target) }
        }
    }
}

@MainActor final class Mods: ObservableObject {
    @Published private(set) var all: [String: [Mod]] = [:]                 // by game
    @Published private(set) var chosen: [String: String] = [:]
    @Published private(set) var working: String?
    @Published var problem: String? { didSet { if let problem { trace("problem: \(problem)") } } }
    /// Builds the games again, with the libraries of the mods that are there now.
    var rebuild: () -> Void = {}
    /// For a mod that is there already: true replaces it, false adds to it, nil leaves it.
    var ask: (String) -> Bool? = Mods.askPlayer
    private let staging = Library.support.appendingPathComponent("Unpacking"), disk = FileManager.default
    private var turn = 0

    init() { for title in Title.all { chosen[title.id] = UserDefaults.standard.string(forKey: "mod." + title.id) } }

    private func trace(_ text: String) { if ProcessInfo.processInfo.environment["CIV_TRACE_LAUNCHER"] != nil { FileHandle.standardError.write(Data("[mods] \(text)\n".utf8)) } }

    func refresh() {
        turn += 1; let now = turn
        Task {
            let found = await Task.detached { Dictionary(uniqueKeysWithValues: Title.all.map { ($0.id, ModFiles.scan($0)) }) }.value
            guard now == turn else { return }
            all = found
        }
    }

    /// The mod that a game starts with, if it is still there.
    func choice(_ id: String) -> Mod? { chosen[id].flatMap { name in all[id]?.first { $0.name == name } } }
    func choose(_ mod: Mod?, for id: String) { chosen[id] = mod?.name; UserDefaults.standard.set(mod?.name, forKey: "mod." + id) }

    func reveal(_ title: Title, _ mod: Mod? = nil) {
        try? disk.createDirectory(at: title.mods, withIntermediateDirectories: true)
        NSWorkspace.shared.open(mod.map { title.mods.appendingPathComponent($0.name) } ?? title.mods)
    }
    func remove(_ mod: Mod, from title: Title) {
        do { try disk.trashItem(at: title.mods.appendingPathComponent(mod.name), resultingItemURL: nil) } catch { problem = error.localizedDescription }
        if chosen[title.id] == mod.name { choose(nil, for: title.id) }
        refresh()
    }

    func add(_ files: [URL], to title: Title) {
        guard working == nil, !files.isEmpty else { return }
        problem = nil; working = "Adding…"
        Task {
            var build = false, notes: [String] = [], added: (String, String)?
            for file in files {
                working = "Adding “\(ModFiles.title(file))”…"
                let folder = staging.appendingPathComponent(UUID().uuidString)
                defer { try? disk.removeItem(at: folder) }
                do {
                    let found = try await Task.detached { () -> [(URL, String?)] in
                        try ModFiles.unpack(file, to: folder)
                        return ModFiles.mods(in: folder).map { ($0, ModFiles.game(of: $0, in: folder)) }
                    }.value
                    if found.isEmpty { throw ModFiles.Failure("“\(file.lastPathComponent)” holds no mod: there is no folder with an Assets folder in it.") }
                    for (from, game) in found {
                        let target = Title.all.first { $0.id == game } ?? title
                        let name = from.path == folder.path ? ModFiles.title(file) : from.lastPathComponent     // mods look for their own files under this name
                        let old = ModFiles.child(target.mods, name.lowercased()), place = old ?? target.mods.appendingPathComponent(name)
                        try disk.createDirectory(at: target.mods, withIntermediateDirectories: true)
                        if let old {
                            guard let replace = ask(name) else { continue }
                            if replace { try disk.trashItem(at: old, resultingItemURL: nil); try disk.moveItem(at: from, to: place) }
                            else { try await Task.detached { try ModFiles.merge(from, into: place) }.value }
                        } else { try disk.moveItem(at: from, to: place) }
                        if ModFiles.library(of: place) != nil { build = true }
                        if target != title { notes.append("“\(name)” is for \(target.short), so it went there.") }
                        added = (place.lastPathComponent, target.id); trace("added \(name) to \(target.id)")
                    }
                } catch { problem = error.localizedDescription }
            }
            try? disk.removeItem(at: staging)
            if problem == nil, !notes.isEmpty { problem = notes.joined(separator: " ") }
            if let (name, id) = added { chosen[id] = name; UserDefaults.standard.set(name, forKey: "mod." + id) }       // what was added is what the player wants to try
            working = nil; refresh()
            if build { rebuild() }
        }
    }
    private static func askPlayer(_ name: String) -> Bool? {
        let box = NSAlert(); box.messageText = "“\(name)” is already there."
        box.informativeText = "Replace it if this is a complete new version; the old one goes to the Trash. Add to it if this is a patch or an add-on for the mod."
        for text in ["Replace", "Add to It", "Cancel"] { box.addButton(withTitle: text) }
        switch box.runModal() { case .alertFirstButtonReturn: return true; case .alertSecondButtonReturn: return false; default: return nil }
    }

    /// For pictures of the window (--shot).
    func pretend() {
        turn += 1
        all = ["bts": [Mod(name: "Realism Invictus", own: false, library: true), Mod(name: "Caveman2Cosmos", own: false, library: true, state: .build), Mod(name: "Old Library Mod", own: false, library: true, state: .never), Mod(name: "Better Maps", own: false)] + ModFiles.own["bts"]!.sorted().map { Mod(name: $0, own: true) }, "civ4": ModFiles.own["civ4"]!.sorted().map { Mod(name: $0, own: true) }]
        chosen = ["bts": "Realism Invictus"]
    }
}

/// Takes the place of the big picture; the cards below stay, and choose whose mods are shown.
struct ModsPage: View {
    let title: Title
    @ObservedObject var mods: Mods
    @ObservedObject var library: Library
    let back: () -> Void
    private var list: [Mod] { mods.all[title.id] ?? [] }
    var body: some View {
        VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 12) {
                Button(action: back) { Label("Back", systemImage: "chevron.left") }.keyboardShortcut(.cancelAction)
                Text("Mods for \(title.short)").font(.custom("Palatino-Bold", size: 25)).foregroundStyle(Palette.pale)
                Spacer()
                if let working = mods.working { ProgressView().controlSize(.small); Text(working).lineLimit(1) }
                Button("Show Folder") { mods.reveal(title) }
                Button("Add Mod…", action: choose).disabled(mods.working != nil)
            }.controlSize(.large)
            ScrollView {
                VStack(alignment: .leading, spacing: 6) {
                    row(nil)
                    let added = list.filter { !$0.own }, own = list.filter(\.own)
                    heading("Added by you")
                    if added.isEmpty { Text("Drop a mod here: a zip, 7z or rar as downloaded, or its folder.").foregroundStyle(.white.opacity(0.7)).padding(.vertical, 8).padding(.horizontal, 12) }
                    ForEach(added) { row($0) }
                    if !own.isEmpty { heading("Came with the game"); ForEach(own) { row($0) } }
                }.padding(10)
            }.background(RoundedRectangle(cornerRadius: 10, style: .continuous).fill(.black.opacity(0.35)))
            Text("Civ IV plays one mod at a time. Mods that change the program file itself can’t do that here, but the rest of such a mod can still work.")
                .font(.system(size: 12)).foregroundStyle(.white.opacity(0.75)).fixedSize(horizontal: false, vertical: true)
        }.padding(.horizontal, 28).padding(.vertical, 20).disabled(library.busy)
    }
    private func heading(_ text: String) -> some View { Text(text).font(.headline).foregroundStyle(Palette.gold).padding(.top, 10).padding(.leading, 4) }
    private func row(_ mod: Mod?) -> some View {
        let on = mods.choice(title.id) == mod, usable = mod?.state != .never
        return HStack(spacing: 10) {
            Button { mods.choose(mod, for: title.id) } label: {
                HStack(spacing: 11) {
                    Image(systemName: on ? "largecircle.fill.circle" : "circle").font(.system(size: 16)).foregroundStyle(on ? Palette.gold : .white.opacity(0.5)).accessibilityHidden(true)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(mod?.name ?? "No mod").font(.system(size: 14, weight: .medium)).lineLimit(1).truncationMode(.middle)
                        if mod?.state == .build { Text("Brings its own game library, which has to be built in first").font(.caption).foregroundStyle(Palette.gold) }
                        if mod?.state == .never { Text("Its game library can’t be translated, so this mod can’t be played here").font(.caption).foregroundStyle(Palette.gold) }
                    }
                    Spacer(minLength: 0)
                }.contentShape(Rectangle())
            }.buttonStyle(.plain).disabled(!usable).accessibilityAddTraits(on ? .isSelected : [])
            if let mod {
                if mod.state == .build { Button("Build Now") { mods.rebuild() } }
                Menu {
                    Button("Show in Finder") { mods.reveal(title, mod) }
                    if !mod.own { Button("Move to Trash") { mods.remove(mod, from: title) } }
                } label: { Image(systemName: "ellipsis").accessibilityLabel("More for \(mod.name)") }.menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize()
            }
        }.padding(.horizontal, 12).padding(.vertical, 7)
            .background(RoundedRectangle(cornerRadius: 7, style: .continuous).fill(on ? Palette.gold.opacity(0.16) : .white.opacity(0.045)))
    }
    private func choose() {
        let panel = NSOpenPanel(); panel.allowsMultipleSelection = true; panel.canChooseDirectories = true; panel.prompt = "Add"; panel.message = "Choose a mod for \(title.short): a zip, 7z or rar, or the mod’s own folder."
        if panel.runModal() == .OK { mods.add(panel.urls, to: title) }
    }
}
