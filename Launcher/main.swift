// SPDX-License-Identifier: GPL-3.0-or-later
import AppKit
import SwiftUI
import UniformTypeIdentifiers

/// Plain observable state: SwiftUI's @State needs Xcode, and this builds with the Command Line Tools.
@MainActor final class ViewState: ObservableObject {
    @Published var dropping = false
    @Published var showingControls = false
    @Published var mods = false
    @Published var removing = false
    @Published var hovering: String?
}

let windowSize = CGSize(width: 1000, height: 668), appName = "Civ IV for Mac"

struct LauncherView: View {
    @ObservedObject var library: Library
    @ObservedObject var settings: Settings
    @ObservedObject var view: ViewState
    @ObservedObject var mods: Mods
    @ObservedObject var updater: Updater
    private var title: Title { Title.all.first { $0.id == settings.game } ?? Title.all[2] }

    var body: some View {
        VStack(spacing: 0) {
            Group {
                if view.mods { ModsPage(title: title, mods: mods, library: library) { view.mods = false }.background { Scene(id: title.id, art: library.art[title.id]).blur(radius: 14, opaque: true).overlay(Palette.ink.opacity(0.72)) } } else { hero }
            }.frame(width: windowSize.width, height: 456).clipped()
            Rectangle().fill(LinearGradient(colors: [Palette.bronze.opacity(0.2), Palette.gold, Palette.bronze.opacity(0.2)], startPoint: .leading, endPoint: .trailing)).frame(height: 1)
            HStack(spacing: 14) { ForEach(Title.all) { card($0) } }.padding(.horizontal, 24).padding(.top, 18).padding(.bottom, 14)
            footer.padding(.horizontal, 24).frame(maxHeight: .infinity)
        }
        .frame(width: windowSize.width, height: windowSize.height)
        .background(LinearGradient(colors: [Palette.panel, Palette.ink], startPoint: .top, endPoint: .bottom))
        .overlay(alignment: .top) { notice }
        .overlay { if view.dropping && !library.busy { RoundedRectangle(cornerRadius: 8).strokeBorder(Palette.gold, lineWidth: 5).allowsHitTesting(false) } }
        .preferredColorScheme(.dark).tint(Palette.gold)
        .onDrop(of: [.fileURL], isTargeted: $view.dropping) { items in
            guard !library.busy, !items.isEmpty else { return false }
            Task { @MainActor in
                var files: [URL] = []
                for item in items { if let url = await withCheckedContinuation({ done in _ = item.loadObject(ofClass: URL.self) { url, _ in done.resume(returning: url) } }) { files.append(url) } }
                dropped(files)
            }
            return true
        }
        .sheet(isPresented: $view.showingControls) { Controls() }
        .confirmationDialog("Move the four games to the Trash?", isPresented: $view.removing) {
            Button("Move to Trash", role: .destructive) { library.removeAll() }
        } message: { Text("Your saves are kept. Mods you added go to the Trash too. You can build the games again from your installer.") }
    }

    /// GOG's installer builds the games; anything else is a mod for the game that is shown.
    func dropped(_ files: [URL]) {
        guard let first = files.first else { return }
        if first.pathExtension.lowercased() == "bin" || first.lastPathComponent.lowercased().hasPrefix("setup_civilization4") { library.build(from: first) }
        else if !library.built.contains(title.id) { if ModFiles.isFolder(first) { library.problem = "Build the games first, then add mods." } else { library.build(from: first) } }
        else { view.mods = true; mods.add(files, to: title) }
    }

    private var hero: some View {
        ZStack(alignment: .bottomLeading) {
            Scene(id: title.id, art: library.art[title.id]).id(title.id).transition(.opacity)
            LinearGradient(stops: [.init(color: .clear, location: 0.52), .init(color: Palette.ink.opacity(0.72), location: 1)], startPoint: .top, endPoint: .bottom)
            RadialGradient(colors: [Palette.ink.opacity(0.85), .clear], center: .bottomLeading, startRadius: 0, endRadius: 620)
            VStack(alignment: .leading, spacing: 0) {
                Lettering(title: title, art: library.art[title.id], width: title.id == "bts" && library.art["bts"] != nil ? 430 : 480).id(title.id).frame(maxWidth: .infinity, alignment: title.id == "bts" && library.art["bts"] != nil ? .trailing : .leading)
                Spacer()
                Text(title.line).font(.custom("Palatino", size: 21)).foregroundStyle(.white).shadow(color: .black, radius: 4)
                GameControls(title: title, library: library, settings: settings, view: view, mods: mods).frame(height: 54).padding(.top, 14)
            }.padding(.horizontal, 32).padding(.top, 34).padding(.bottom, 26)
        }
    }

    private func card(_ each: Title) -> some View {
        let on = each == title, warm = on || view.hovering == each.id
        return Button { withAnimation(.easeInOut(duration: 0.35)) { settings.game = each.id } } label: {
            ZStack(alignment: .bottomLeading) {
                Scene(id: each.id, art: library.art[each.id])
                LinearGradient(colors: [.clear, .black.opacity(0.85)], startPoint: .center, endPoint: .bottom)
                HStack(alignment: .firstTextBaseline) {
                    Text(each.short).font(.custom("Palatino-Bold", size: 15)).foregroundStyle(on ? Palette.pale : .white)
                    Spacer()
                    Text(each.year).font(.custom("Palatino", size: 12)).foregroundStyle(.white.opacity(0.7))
                }.padding(.horizontal, 11).padding(.bottom, 8)
            }
            .frame(height: 104).brightness(warm ? 0 : -0.12).saturation(warm ? 1 : 0.75)
            .clipShape(RoundedRectangle(cornerRadius: 9, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: 9, style: .continuous).strokeBorder(on ? Palette.gold : .white.opacity(0.16), lineWidth: on ? 2.5 : 1))
            .shadow(color: on ? Palette.gold.opacity(0.35) : .clear, radius: 9).contentShape(Rectangle())
        }.buttonStyle(.plain).onHover { view.hovering = $0 ? each.id : nil }.accessibilityLabel(each.name).accessibilityAddTraits(on ? .isSelected : [])
    }

    private var footer: some View {
        HStack(spacing: 16) {
            Picker("Display", selection: $settings.window) { Text("Full screen").tag(false); Text("Window").tag(true) }.frame(width: 178)
            Picker("Size", selection: Binding(get: { settings.sizes.contains { $0.0 == settings.size } ? settings.size : "display" }, set: { settings.size = $0 })) {
                ForEach(settings.sizes, id: \.0) { Text($0.1).tag($0.0) }
            }.frame(width: 236).help("The games draw their text in pixels: a smaller size means larger text.")
            Toggle("Sound", isOn: $settings.sound).toggleStyle(.switch)
            Spacer()
            if let part = updater.progress { ProgressView(value: part).frame(width: 90).accessibilityLabel("Downloading the update") }
            else if let new = updater.found { Button("Get \(new.version)") { updater.install() }.buttonStyle(.borderedProminent).help("Version \(new.version) is out. The launcher downloads it from GitHub, opens again and updates your games. Saves and mods are kept.") }
            Button("Controls…") { view.showingControls = true }
        }.controlSize(.large).disabled(library.busy)
    }

    @ViewBuilder private var notice: some View {
        if let problem = library.problem ?? mods.problem ?? updater.problem {
            HStack(alignment: .firstTextBaseline, spacing: 10) {
                Image(systemName: "exclamationmark.triangle.fill").foregroundStyle(Palette.gold).accessibilityHidden(true)
                Text(problem).fixedSize(horizontal: false, vertical: true).textSelection(.enabled)
                Spacer(minLength: 0)
                if library.problem != nil, let suspect = library.suspect, mods.addons[suspect.id]?.on == true { Button("Turn Add-on Off") { mods.turn(false, for: suspect); library.problem = nil; library.suspect = nil } }
                if library.problem != nil { Button("Show Logs", action: library.showLogs) }
                Button("Dismiss", systemImage: "xmark") { library.problem = nil; library.suspect = nil; mods.problem = nil; updater.problem = nil }.labelStyle(.iconOnly)
            }
            .padding(12).background(RoundedRectangle(cornerRadius: 10, style: .continuous).fill(.black.opacity(0.9)))
            .overlay(RoundedRectangle(cornerRadius: 10, style: .continuous).strokeBorder(Palette.gold.opacity(0.7)))
            .padding(12)
        }
    }
}

/// How far the build is, or what it waits for. Also on the Mods page, where adding a mod can start one.
struct BuildStatus: View {
    @ObservedObject var library: Library
    @ViewBuilder var body: some View {
        if library.activity == .building {
            HStack(spacing: 16) {
                VStack(alignment: .leading, spacing: 7) {
                    ProgressView(value: library.progress).tint(Palette.gold).accessibilityLabel(library.step)
                    HStack { Text(library.step); Spacer(); Text("\(Int(library.progress * 100))%").monospacedDigit() }
                        .font(.system(size: 13, weight: .medium)).foregroundStyle(.white.opacity(0.9))
                }.frame(width: 520)
                Button("Cancel") { library.cancel() }.controlSize(.large)
            }
        } else if library.activity == .needsTools {
            HStack(spacing: 16) {
                BigButton(text: "Get Apple’s Tools", action: library.installTools).frame(width: 230)
                Text("Building needs Apple’s free Command Line Tools.\nInstall them, and the build starts by itself.").font(.system(size: 13)).foregroundStyle(.white.opacity(0.9))
                Button("Cancel") { library.cancel() }.controlSize(.large)
            }
        }
    }
}

struct GameControls: View {
    let title: Title
    @ObservedObject var library: Library
    @ObservedObject var settings: Settings
    @ObservedObject var view: ViewState
    @ObservedObject var mods: Mods

    @ViewBuilder var body: some View {
        if library.activity == .building || library.activity == .needsTools {
            BuildStatus(library: library)
        } else if library.built.contains(title.id) {
            HStack(spacing: 12) {
                BigButton(text: library.activity == .playing(title.id) ? "Playing" : "Play", icon: "play.fill") { play() }.frame(width: 220).keyboardShortcut(.defaultAction)
                Button(mods.choice(title.id).map { "Mod: " + ($0.name.count > 34 ? $0.name.prefix(32) + "…" : $0.name) } ?? "Mods…") { view.mods = true }.controlSize(.large).fixedSize().help("Choose or add mods for \(title.short)")
                if library.outdated { Button("Update…") { again() }.controlSize(.large).help("This launcher can build a newer version of the games. Your saves are kept.") }
                Menu {
                    Button("Show Saves and Settings") { library.reveal(title.folder) }
                    Divider()
                    Button("Build Again with Added Mods") { library.build(from: nil) }.disabled(!library.canRebuild)
                    Button("Build Again from Installer…", action: choose)
                    Button("Remove the Games…") { view.removing = true }
                } label: { Image(systemName: "ellipsis").accessibilityLabel("More") }.menuIndicator(.hidden).controlSize(.large).fixedSize()
            }.disabled(library.busy)
        } else {
            HStack(spacing: 16) {
                BigButton(text: "Choose Installer…", action: choose).frame(width: 230)
                Text("Your own copy from GOG: The Complete Edition’s offline\ninstaller. One build makes all four games.").font(.system(size: 13)).foregroundStyle(.white.opacity(0.9))
            }.disabled(library.busy)
        }
    }

    private func play() {
        let mod = mods.choice(title.id), addon = mods.addons[title.id]
        if addon?.state == .build && addon?.on == true || mod?.state == .build || mod?.state == .never { view.mods = true } else { library.play(title, settings, mod: mod?.name) }
    }
    private func again() { if library.canRebuild { library.build(from: nil) } else { choose() } }
    private func choose() {
        let panel = NSOpenPanel()
        panel.message = "Choose GOG’s offline installer, setup_civilization4_complete. Its second file, ending in -1.bin, must be in the same folder."
        panel.prompt = "Build Games"
        panel.allowedContentTypes = ["exe", "bin"].compactMap { UTType(filenameExtension: $0) }
        if panel.runModal() == .OK, let url = panel.url { library.build(from: url) }
    }
}

struct BigButton: View {
    let text: String
    var icon: String?
    let action: () -> Void
    @Environment(\.isEnabled) private var enabled
    var body: some View {
        Button(action: action) {
            HStack(spacing: 10) {
                if let icon { Image(systemName: icon).font(.system(size: 17)).accessibilityHidden(true) }
                Text(text)
            }.font(.custom("Palatino-Bold", size: 21)).foregroundStyle(Color(red: 0.16, green: 0.09, blue: 0.02)).frame(maxWidth: .infinity).frame(height: 50)
                .background(RoundedRectangle(cornerRadius: 9, style: .continuous).fill(LinearGradient(colors: [Palette.pale, Palette.gold, Color(red: 0.76, green: 0.53, blue: 0.22)], startPoint: .top, endPoint: .bottom)))
                .overlay(RoundedRectangle(cornerRadius: 9, style: .continuous).strokeBorder(.white.opacity(0.45), lineWidth: 1))
                .shadow(color: .black.opacity(0.5), radius: 6, y: 3).opacity(enabled ? 1 : 0.5).contentShape(Rectangle())
        }.buttonStyle(.plain)
    }
}

struct Controls: View {
    @Environment(\.dismiss) private var dismiss
    private let rows = [("Map", [("Left click", "Select. Right click: send the selected unit there"), ("Pinch or scroll", "Zoom, from the street to the globe"), ("⌘S, ⌘L", "Save, load"), ("Return", "End the turn"), ("Space", "The unit skips this turn"), ("Esc", "Menu, and out of any screen")]),
                        ("On a Mac", [("⌘", "Works as Ctrl, and so does Control"), ("⌥", "Works as Alt: ⌥-click declares war or picks everyone"), ("⌘H, ⌘Q", "Hide, quit"), ("Fn+F1 … F12", "The advisors, unless your function keys are set as standard")])]
    var body: some View {
        VStack(alignment: .leading, spacing: 16) {
            Text("Controls").font(.custom("Palatino-Bold", size: 24)).foregroundStyle(Palette.pale)
            ForEach(rows, id: \.0) { section in
                VStack(alignment: .leading, spacing: 7) {
                    Text(section.0).font(.headline).foregroundStyle(Palette.gold)
                    ForEach(section.1, id: \.0) { row in
                        HStack(alignment: .firstTextBaseline) { Text(row.0).fontWeight(.semibold).frame(width: 110, alignment: .leading); Text(row.1) }
                    }
                }
            }
            Text("Everything else is as in the manual. Mods: open a game’s Mods page, or drop one on this window.").font(.callout).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            HStack { Spacer(); Button("Done") { dismiss() }.keyboardShortcut(.defaultAction) }
        }.padding(24).frame(width: 520)
    }
}

@MainActor final class AppDelegate: NSObject, NSApplicationDelegate {
    static let shared = AppDelegate()
    var library: Library!
    func applicationShouldTerminateAfterLastWindowClosed(_ app: NSApplication) -> Bool { if case .playing = library.activity { false } else { true } }
    @objc func about(_ sender: Any?) {
        let text = "By PatrickWalshCreates, with guidance from a very helpful AI. An unofficial fan project, not affiliated with Firaxis Games, 2K or GOG. You need your own copy of the games."
        let style = NSMutableParagraphStyle(); style.alignment = .center
        NSApp.orderFrontStandardAboutPanel(options: [.credits: NSAttributedString(string: text, attributes: [
            .font: NSFont.systemFont(ofSize: NSFont.smallSystemFontSize), .foregroundColor: NSColor.labelColor, .paragraphStyle: style])])
    }
    func applicationWillTerminate(_ note: Notification) { if library.activity == .building { library.cancel() } }
    var opened: ([URL]) -> Void = { _ in }
    func application(_ app: NSApplication, open urls: [URL]) { opened(urls) }
    func applicationDidBecomeActive(_ note: Notification) { library.refreshed() }          // the player may have changed a Mods folder in Finder
}

// Helpers: --icon <png> draws the app icon, --game-icon <id> <Files> <png> a game's, --scene <id> <png> [w h] a drawn scene,
// --shot <png> [state] [game] [Files] the window.
@MainActor func write<V: View>(_ view: V, _ size: CGSize, _ scale: CGFloat, _ path: String) {
    let host = NSHostingView(rootView: view.frame(width: size.width, height: size.height))
    host.frame = CGRect(origin: .zero, size: size)
    let off = NSWindow(contentRect: host.frame, styleMask: .borderless, backing: .buffered, defer: false)
    off.contentView = host; off.backgroundColor = .clear; off.appearance = NSAppearance(named: .darkAqua)
    RunLoop.main.run(until: Date().addingTimeInterval(0.6))
    let image = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size.width * scale), pixelsHigh: Int(size.height * scale), bitsPerSample: 8,
                                 samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    image.size = size
    host.cacheDisplay(in: host.bounds, to: image)
    try! image.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: path))
}

@MainActor func launch() {
    let app = NSApplication.shared
    let arguments = CommandLine.arguments
    func argument(_ n: Int) -> String? { arguments.count > n ? arguments[n] : nil }
    if arguments.count > 2, ["--icon", "--game-icon", "--scene", "--shot"].contains(arguments[1]) { app.setActivationPolicy(.prohibited) }
    if arguments.count > 2, arguments[1] == "--icon" { write(AppMark().padding(100), CGSize(width: 1024, height: 1024), 1, arguments[2]); exit(0) }
    if arguments.count > 4, arguments[1] == "--game-icon", let title = Title.all.first(where: { $0.id == arguments[2] }) {
        write(GameIcon(title: title, art: SceneArt.load(from: URL(fileURLWithPath: arguments[3]))[title.id]).padding(100), CGSize(width: 1024, height: 1024), 1, arguments[4]); exit(0)
    }
    if arguments.count > 3, arguments[1] == "--scene" {
        write(Scene(id: arguments[2]), CGSize(width: Double(argument(4) ?? "") ?? 1600, height: Double(argument(5) ?? "") ?? 900), 1, arguments[3]); exit(0)
    }
    let library = Library(), settings = Settings(), view = ViewState(), mods = Mods(), updater = Updater()
    mods.rebuild = { library.build(from: nil) }
    library.refreshed = { mods.refresh() }
    if arguments.count > 2, arguments[1] == "--shot" {
        let art = argument(5).map { SceneArt.load(from: URL(fileURLWithPath: $0)) } ?? [:], before = settings.game
        library.pretend(built: Set(art.keys), art: art); settings.game = argument(4) ?? "bts"
        switch argument(3) {
        case "building": library.activity = .building; library.progress = 0.62; library.step = "Translating the games for Apple silicon"
        case "tools": library.activity = .needsTools
        case "mods": mods.pretend(); view.mods = true
        case "mods-building", "mods-tools":
            mods.pretend(state: .build); view.mods = true
            library.activity = argument(3) == "mods-tools" ? .needsTools : .building; library.progress = 0.62; library.step = "Translating the games for Apple silicon"
        case "mod": mods.pretend()
        case "problem": library.problem = "The installer has a second file, “setup_civilization4_complete_2.0.0.4-1.bin”. Put it in the same folder and try again."
        case "controls": write(Controls().background(Palette.panel), CGSize(width: 520, height: 520), 2, arguments[2]); settings.game = before; exit(0)
        default: break
        }
        write(LauncherView(library: library, settings: settings, view: view, mods: mods, updater: updater), windowSize, 2, arguments[2]); settings.game = before; exit(0)
    }
    AppDelegate.shared.library = library
    let root = LauncherView(library: library, settings: settings, view: view, mods: mods, updater: updater)
    AppDelegate.shared.opened = root.dropped
    app.delegate = AppDelegate.shared
    app.setActivationPolicy(.regular)
    let bar = NSMenu()
    func submenu(_ title: String, _ items: [NSMenuItem]) {
        let item = NSMenuItem(), menu = NSMenu(title: title)
        items.forEach(menu.addItem); item.submenu = menu; bar.addItem(item)
    }
    let look = NSMenuItem(title: "Check for Updates…", action: #selector(Updater.checkNow(_:)), keyEquivalent: ""), auto = NSMenuItem(title: "Check for Updates When Opened", action: #selector(Updater.toggle(_:)), keyEquivalent: "")
    look.target = updater; auto.target = updater; auto.state = updater.automatic ? .on : .off
    submenu(appName, [
        NSMenuItem(title: "About " + appName, action: #selector(AppDelegate.about(_:)), keyEquivalent: ""), .separator(), look, auto, .separator(),
        NSMenuItem(title: "Hide " + appName, action: #selector(NSApplication.hide(_:)), keyEquivalent: "h"),
        NSMenuItem(title: "Quit " + appName, action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")])
    submenu("Edit", [NSMenuItem(title: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c"),
                     NSMenuItem(title: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")])
    submenu("Window", [NSMenuItem(title: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m"),
                       NSMenuItem(title: "Close", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")])
    app.mainMenu = bar
    let window = NSWindow(contentRect: NSRect(origin: .zero, size: windowSize), styleMask: [.titled, .closable, .miniaturizable], backing: .buffered, defer: false)
    window.title = appName
    window.isReleasedWhenClosed = false
    window.contentView = NSHostingView(rootView: root)
    window.center()
    window.makeKeyAndOrderFront(nil)
    app.activate()
    func after(_ flag: String) -> String? { arguments.firstIndex(of: flag).flatMap { arguments.count > $0 + 1 ? arguments[$0 + 1] : nil } }
    if let installer = after("--build") { library.build(from: installer == "-" ? nil : URL(fileURLWithPath: installer)) }
    if let id = after("--play"), let title = Title.all.first(where: { $0.id == id }) { library.play(title, settings, mod: after("--mod")) }
    if let mod = after("--add"), let title = Title.all.first(where: { $0.id == settings.game }) { view.mods = true; mods.add([URL(fileURLWithPath: mod)], to: title) }      // for test.sh
    if arguments.contains("--remove-addon"), let title = Title.all.first(where: { $0.id == settings.game }) { mods.removeAddon(from: title) }      // for test.sh
    if arguments.contains("--updated"), library.outdated, library.canRebuild { library.build(from: nil) }         // the new launcher's first start
    if arguments.contains("--update") { Task { for _ in 0..<80 where updater.found == nil { try? await Task.sleep(for: .milliseconds(250)) }; updater.install() } }     // for test.sh
    updater.check()
    if arguments.contains("--crashed") { library.explainCrash(after("--crashed")) }
    app.run()
}
MainActor.assumeIsolated { launch() }
