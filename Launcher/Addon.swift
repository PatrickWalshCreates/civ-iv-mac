// SPDX-License-Identifier: GPL-3.0-or-later
// Graphics add-ons: a Direct3D 9 library, d3d9.dll, that lies next to the game's program with its own files, as Windows finds it. It is
// told by that name alone. build_game.py translates it and writes its fingerprint into the game's addon.txt; the runtime loads it only
// if the file is still that one. What the launcher put there is listed in .addon/files.txt (the first line is the name), files of the
// game that gave way are in .addon/originals, and .addon/off turns the add-on off.
import CryptoKit
import Foundation

struct Addon: Equatable { let name: String; var on = true, state = Mod.State.ready }

extension Title { var home: URL { mods.deletingLastPathComponent() } }

enum AddonFiles {
    static let disk = FileManager.default, file = "d3d9.dll"
    static func notes(_ home: URL) -> URL { home.appendingPathComponent(".addon") }
    static func listed(_ home: URL) -> [String] {
        ((try? String(contentsOf: notes(home).appendingPathComponent("files.txt"), encoding: .utf8)) ?? "").split(separator: "\n").map(String.init)
    }

    static func scan(_ title: Title) -> Addon? {
        guard let library = ModFiles.child(title.home, file), let data = try? Data(contentsOf: library, options: .mappedIfSafe) else { return nil }
        let mark = (try? String(contentsOf: title.app.appendingPathComponent("Contents/Resources/addon.txt"), encoding: .utf8))?.trimmingCharacters(in: .whitespacesAndNewlines)
        let hash = SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
        return Addon(name: listed(title.home).first ?? file, on: !disk.fileExists(atPath: notes(title.home).appendingPathComponent("off").path),
                     state: mark == hash + "\tyes" ? .ready : mark == hash + "\tno" ? .never : .build)
    }
    static func turn(_ on: Bool, _ title: Title) throws {
        let off = notes(title.home).appendingPathComponent("off")
        if on { if disk.fileExists(atPath: off.path) { try disk.removeItem(at: off) } }
        else { try disk.createDirectory(at: notes(title.home), withIntermediateDirectories: true); try Data().write(to: off) }
    }

    /// The machine a Windows library is for; the games are 32-bit programs (0x14c).
    static func machine(_ url: URL) -> Int {
        guard let d = try? Data(contentsOf: url, options: .mappedIfSafe), d.count > 64, d[0] == 77, d[1] == 90 else { return 0 }
        let at = Int(d[60]) | Int(d[61]) << 8 | Int(d[62]) << 16 | Int(d[63]) << 24
        return at + 6 <= d.count && d[at] == 80 && d[at + 1] == 69 ? Int(d[at + 4]) | Int(d[at + 5]) << 8 : 0
    }
    /// The folders with a d3d9.dll in an unpacked archive, the highest first. What lies in a mod belongs to the mod.
    static func folders(in top: URL) -> [URL] {
        var level = [top], found: [URL] = []
        for _ in 0..<7 {
            level.removeAll { ModFiles.child($0, "assets").map(ModFiles.isFolder) == true }
            found += level.filter { ModFiles.child($0, file) != nil }
            level = level.flatMap { ModFiles.list($0).filter(ModFiles.isFolder) }
        }
        return found
    }

    /// Puts an add-on's files next to the game's. Programs, and libraries that the game has itself, stay out: they would replace what was translated. Returns those.
    static func install(_ from: URL, as name: String, to home: URL) throws -> [String] {
        let notes = notes(home), before = listed(home)
        var files = Array(before.dropFirst()), skipped: [String] = []
        try disk.createDirectory(at: notes, withIntermediateDirectories: true)
        func save() throws { try ([before.first ?? name] + files).joined(separator: "\n").write(to: notes.appendingPathComponent("files.txt"), atomically: true, encoding: .utf8) }
        func put(_ folder: URL, _ path: String) throws {
            for item in ModFiles.list(folder) {
                let to = path.isEmpty ? home : home.appendingPathComponent(path)
                let target = ModFiles.child(to, item.lastPathComponent.lowercased()) ?? to.appendingPathComponent(item.lastPathComponent)
                let place = path.isEmpty ? target.lastPathComponent : path + "/" + target.lastPathComponent
                if ModFiles.isFolder(item) { if place.lowercased() != "mods" { try put(item, place) }; continue }
                let kind = item.pathExtension.lowercased(), there = disk.fileExists(atPath: target.path)
                if !files.contains(place) {
                    if kind == "exe" || there && place.lowercased() != file && ["dll", "pyd"].contains(kind) { skipped.append(place); continue }
                    if there {
                        let kept = notes.appendingPathComponent("originals/" + place)
                        try disk.createDirectory(at: kept.deletingLastPathComponent(), withIntermediateDirectories: true); try disk.moveItem(at: target, to: kept)
                    }
                    files.append(place); try save()              // first, so that a stop halfway leaves nothing unlisted
                } else if there { try disk.removeItem(at: target) }
                try disk.createDirectory(at: to, withIntermediateDirectories: true); try disk.moveItem(at: item, to: target)
            }
        }
        try put(from, ""); try save()
        return skipped
    }

    /// Takes an add-on out again: its files go to the Trash in one folder, and the game's own come back. Without a list only the library goes.
    static func remove(from home: URL, through staging: URL) throws {
        let list = listed(home), notes = notes(home)
        guard let name = list.first else {
            if let library = ModFiles.child(home, file) { try disk.trashItem(at: library, resultingItemURL: nil) }
            if disk.fileExists(atPath: notes.path) { try disk.removeItem(at: notes) }
            return
        }
        let bin = staging.appendingPathComponent(UUID().uuidString), out = bin.appendingPathComponent(name.replacingOccurrences(of: "/", with: "-"))
        defer { try? disk.removeItem(at: bin) }
        try disk.createDirectory(at: out, withIntermediateDirectories: true)
        var folders = Set<String>()
        for place in list.dropFirst() where !place.split(separator: "/").contains("..") {
            let from = home.appendingPathComponent(place), to = out.appendingPathComponent(place)
            if disk.fileExists(atPath: from.path) { try disk.createDirectory(at: to.deletingLastPathComponent(), withIntermediateDirectories: true); try disk.moveItem(at: from, to: to) }
            let kept = notes.appendingPathComponent("originals/" + place)
            if disk.fileExists(atPath: kept.path) { try disk.moveItem(at: kept, to: from) }
            var up = place.split(separator: "/").dropLast(); while !up.isEmpty { folders.insert(up.joined(separator: "/")); up = up.dropLast() }
        }
        for folder in folders.sorted(by: { $0.count > $1.count }) { rmdir(home.appendingPathComponent(folder).path) }      // only if nothing is left in it
        try disk.trashItem(at: out, resultingItemURL: nil); try disk.removeItem(at: notes)
    }
}
