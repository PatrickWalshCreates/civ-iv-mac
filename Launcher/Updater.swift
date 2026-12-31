// SPDX-License-Identifier: GPL-3.0-or-later
// Newer launchers. GitHub is asked for the latest release when the launcher opens (the app menu can turn that off); nothing is downloaded
// before the player says so, and the games are then built again by the new launcher (--updated). The download must match the SHA-256 that GitHub gives for it, be whole, and be this app in a newer version.
import AppKit
import CryptoKit
import SwiftUI

@MainActor final class Updater: NSObject, ObservableObject {
    struct Release: Equatable { let version: String, page: URL, image: URL, digest: String }
    @Published private(set) var found: Release?
    @Published private(set) var progress: Double?
    @Published var problem: String?
    @AppStorage("checkForUpdates") var automatic = true
    static let repository = "PatrickWalshCreates/civ-iv-mac", image = "Civ-IV-Mac.dmg"
    private let disk = FileManager.default
    private struct Failure: LocalizedError { let text: String; init(_ text: String) { self.text = text }; var errorDescription: String? { text } }

    static var current: String { Bundle.main.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String ?? "0" }
    private static var feed: URL {                           // the other one is for Launcher/test.sh
        ProcessInfo.processInfo.environment["CIV_TEST_FEED"].flatMap(URL.init(string:)) ?? URL(string: "https://api.github.com/repos/\(repository)/releases/latest")!
    }
    private func trace(_ text: String) { if ProcessInfo.processInfo.environment["CIV_TRACE_LAUNCHER"] != nil { FileHandle.standardError.write(Data("[updater] \(text)\n".utf8)) } }

    nonisolated static func newer(_ a: String, than b: String) -> Bool {
        func parts(_ s: String) -> [Int] { s.split(separator: ".").map { Int($0) ?? 0 } }
        let x = parts(a), y = parts(b)
        for k in 0..<max(x.count, y.count) { let p = k < x.count ? x[k] : 0, q = k < y.count ? y[k] : 0; if p != q { return p > q } }
        return false
    }

    func check(asked: Bool = false) {
        guard progress == nil, asked || automatic else { return }
        Task {
            do {
                var request = URLRequest(url: Self.feed, cachePolicy: .reloadIgnoringLocalCacheData, timeoutInterval: 15); request.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
                let (data, answer) = try await URLSession.shared.data(for: request)
                guard (answer as? HTTPURLResponse)?.statusCode == 200, let release = Self.read(data) else { throw Failure("GitHub gave no answer that makes sense. Try again later.") }
                found = Self.newer(release.version, than: Self.current) ? release : nil
                trace(found.map { "found \($0.version)" } ?? "none newer")
                if asked, found == nil { let a = NSAlert(); a.messageText = "You have the newest version."; a.informativeText = "Civ IV for Mac \(Self.current)"; a.runModal() }
            } catch { trace("problem: \(error.localizedDescription)"); if asked { problem = "Looking for an update didn’t work: \(error.localizedDescription)" } }
        }
    }

    private static func read(_ data: Data) -> Release? {
        guard let all = try? JSONSerialization.jsonObject(with: data) as? [String: Any], let tag = all["tag_name"] as? String, let page = (all["html_url"] as? String).flatMap(URL.init(string:)),
              let assets = all["assets"] as? [[String: Any]], let asset = assets.first(where: { $0["name"] as? String == image }),
              let link = (asset["browser_download_url"] as? String).flatMap(URL.init(string:)), let digest = asset["digest"] as? String, digest.hasPrefix("sha256:") else { return nil }
        return Release(version: tag.hasPrefix("v") ? String(tag.dropFirst()) : tag, page: page, image: link, digest: String(digest.dropFirst(7)).lowercased())
    }

    func install() {
        guard let release = found, progress == nil else { return }
        let me = Bundle.main.bundleURL, place = me.deletingLastPathComponent()
        // opened from the disk image, or somewhere that isn't ours to write to
        guard me.pathExtension == "app", disk.isWritableFile(atPath: place.path), disk.isWritableFile(atPath: me.path) else { NSWorkspace.shared.open(release.page); return }
        progress = 0; problem = nil
        Task {
            let work = disk.temporaryDirectory.appendingPathComponent("civ4-update-" + UUID().uuidString)
            do {
                try disk.createDirectory(at: work, withIntermediateDirectories: true)
                let image = work.appendingPathComponent(Self.image)
                try await download(release.image, to: image)
                let new = place.appendingPathComponent("." + UUID().uuidString + ".app")
                do {
                    try await Task.detached { try Self.unpack(image, release, work, to: new) }.value
                    _ = try disk.replaceItemAt(me, withItemAt: new)
                } catch { try? disk.removeItem(at: new); throw error }
                try? disk.removeItem(at: work); trace("installed \(release.version)")
                let p = Process(); p.executableURL = URL(fileURLWithPath: "/bin/sh")
                p.arguments = ["-c", "while kill -0 \"$1\" 2>/dev/null; do sleep 0.2; done; [ -n \"$CIV_TEST_FEED\" ] || exec /usr/bin/open \"$0\" --args --updated", me.path, "\(ProcessInfo.processInfo.processIdentifier)"]
                try p.run(); NSApp.terminate(nil)
            } catch { try? disk.removeItem(at: work); progress = nil; problem = "The update didn’t work, and nothing was changed: \(error.localizedDescription)"; trace("problem: \(error.localizedDescription)") }
        }
    }

    // A download task, not URLSession.bytes: byte by byte, GitHub's file took a minute and a half instead of half a second.
    private func download(_ from: URL, to target: URL) async throws {
        var watch: NSKeyValueObservation?; defer { watch?.invalidate() }
        try await withCheckedThrowingContinuation { (done: CheckedContinuation<Void, Error>) in
            let task = URLSession.shared.downloadTask(with: from) { file, answer, error in
                done.resume(with: Result {
                    if let error { throw error }
                    guard let file, (answer as? HTTPURLResponse)?.statusCode == 200 else { throw Failure("GitHub didn’t send the file.") }
                    try FileManager.default.moveItem(at: file, to: target)          // it is gone once this returns
                })
            }
            watch = task.progress.observe(\.fractionCompleted) { [weak self, weak task] now, _ in
                if let task, max(task.countOfBytesReceived, task.countOfBytesExpectedToReceive) > 200 << 20 { task.cancel() }      // far too large
                let part = min(max(now.fractionCompleted, 0), 1); Task { @MainActor in if let self, let shown = self.progress, part > shown { self.progress = part } }
            }
            task.resume()
        }
        progress = 1
    }

    nonisolated private static func unpack(_ image: URL, _ release: Release, _ work: URL, to new: URL) throws {
        guard SHA256.hash(data: try Data(contentsOf: image)).map({ String(format: "%02x", $0) }).joined() == release.digest else { throw Failure("The download doesn’t match its fingerprint.") }
        func run(_ tool: String, _ arguments: [String]) -> Bool {
            let p = Process(); p.executableURL = URL(fileURLWithPath: tool); p.arguments = arguments; p.standardOutput = FileHandle.nullDevice; p.standardError = FileHandle.nullDevice
            guard (try? p.run()) != nil else { return false }; p.waitUntilExit(); return p.terminationStatus == 0
        }
        let volume = work.appendingPathComponent("volume")
        guard run("/usr/bin/hdiutil", ["attach", "-quiet", "-nobrowse", "-readonly", "-mountpoint", volume.path, image.path]) else { throw Failure("The disk image can’t be opened.") }
        defer { _ = run("/usr/bin/hdiutil", ["detach", "-quiet", "-force", volume.path]) }
        let app = volume.appendingPathComponent("Civ IV for Mac.app")
        guard run("/usr/bin/ditto", [app.path, new.path]), run("/usr/bin/codesign", ["--verify", "--strict", "--deep", new.path]) else { throw Failure("The app in it is damaged.") }
        guard let b = Bundle(url: new), b.bundleIdentifier == Bundle.main.bundleIdentifier, b.object(forInfoDictionaryKey: "CFBundleShortVersionString") as? String == release.version else { throw Failure("The app in it isn’t the version it should be.") }
    }

    @objc func checkNow(_ sender: Any?) { check(asked: true) }
    @objc func toggle(_ sender: NSMenuItem) { automatic.toggle(); sender.state = automatic ? .on : .off }
}
