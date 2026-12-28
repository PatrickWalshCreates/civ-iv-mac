// SPDX-License-Identifier: GPL-3.0-or-later
// The launcher's pictures. Its own scenes are drawn in code. Once the games are built, the real title art takes
// their place, read from the player's own files; none of it ships with the launcher.
import AppKit
import SwiftUI

enum Palette {
    static let ink = Color(red: 0.035, green: 0.045, blue: 0.075)
    static let panel = Color(red: 0.07, green: 0.09, blue: 0.14)
    static let gold = Color(red: 0.90, green: 0.72, blue: 0.36)
    static let pale = Color(red: 1.0, green: 0.93, blue: 0.74)
    static let bronze = Color(red: 0.62, green: 0.40, blue: 0.16)
    static func accent(_ id: String) -> Color {
        ["civ4": Color(red: 0.36, green: 0.60, blue: 1.0), "warlords": Color(red: 0.80, green: 0.26, blue: 0.16),
         "bts": Color(red: 0.90, green: 0.52, blue: 0.24)][id] ?? Color(red: 0.24, green: 0.62, blue: 0.56)
    }
}

/// One game's title art from the player's files.
struct SceneArt {
    var back: NSImage?, front: NSImage?, clouds: NSImage?, title: NSImage?

    private static func image(_ url: URL, _ crop: CGRect = CGRect(x: 0, y: 0, width: 1, height: 1), _ size: CGSize) -> NSImage? {
        guard let source = CGImageSourceCreateWithURL(url as CFURL, nil), let whole = CGImageSourceCreateImageAtIndex(source, 0, nil) else { return nil }
        let w = CGFloat(whole.width), h = CGFloat(whole.height)
        return whole.cropping(to: CGRect(x: crop.minX * w, y: crop.minY * h, width: crop.width * w, height: crop.height * h)).map { NSImage(cgImage: $0, size: size) }
    }
    /// Beyond the Sword's letters stand close to the dome in the same picture.
    static func letters(_ size: CGSize) -> Path {
        Path { p in for r in [CGRect(x: 0.262, y: 0.10, width: 0.72, height: 0.205), CGRect(x: 0.345, y: 0.285, width: 0.637, height: 0.095)] {
            p.addRect(CGRect(x: r.minX * size.width, y: r.minY * size.height, width: r.width * size.width, height: r.height * size.height)) } }
    }
    private static func lettersOverDome(_ url: URL) -> NSImage? {
        guard let whole = image(url, CGRect(x: 0, y: 0, width: 1, height: 1), CGSize(width: 1024, height: 768)) else { return nil }
        let part = CGRect(x: 0.262 * 1024, y: 0.10 * 768, width: 0.72 * 1024, height: 0.28 * 768)
        return NSImage(size: part.size, flipped: true) { _ in
            guard let c = NSGraphicsContext.current?.cgContext else { return false }
            c.translateBy(x: -part.minX, y: -part.minY); c.addPath(letters(CGSize(width: 1024, height: 768)).cgPath); c.clip()
            whole.draw(in: CGRect(x: 0, y: 0, width: 1024, height: 768), from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil); return true
        }
    }
    static func load(from files: URL) -> [String: SceneArt] {
        let menus = files.appendingPathComponent("Civ4/Beyond the Sword/Assets/Art/Interface"), full = CGRect(x: 0, y: 0, width: 1, height: 1)
        let camp = files.appendingPathComponent("Civ4/Warlords/Assets/Art/Interface/Main Menu/MainMenuBG1024-2.dds")
        let port = files.appendingPathComponent("Civ4Colonization/Assets/Art/Interface/Main Menu")
        let dome = menus.appendingPathComponent("Main Menu/Beyond_The_Sword_Main_Menu.dds")
        let art = [
            "civ4": SceneArt(back: image(menus.appendingPathComponent("Civ4 Main Menu/stars.dds"), full, CGSize(width: 512, height: 512)),
                             front: image(menus.appendingPathComponent("Civ4 Main Menu/Earth.dds"), CGRect(x: 0, y: 0, width: 1, height: 0.5), CGSize(width: 1024, height: 1024)),
                             clouds: image(menus.appendingPathComponent("Civ4 Main Menu/Clouds2.dds"), full, CGSize(width: 1024, height: 1024)),
                             title: image(menus.appendingPathComponent("Civ4 Main Menu/CivTitle.dds"), full, CGSize(width: 1024, height: 240))),
            "warlords": SceneArt(front: image(camp, CGRect(x: 0, y: 0, width: 1, height: 0.745), CGSize(width: 1024, height: 768)),
                                 title: image(camp, CGRect(x: 0, y: 0.755, width: 1, height: 0.245), CGSize(width: 1024, height: 188))),
            "bts": SceneArt(back: image(menus.appendingPathComponent("Main Menu/Sky.dds"), full, CGSize(width: 1024, height: 768)),
                            front: image(dome, full, CGSize(width: 1024, height: 768)),
                            title: lettersOverDome(dome)),
            "colonization": SceneArt(back: image(port.appendingPathComponent("MainMenuSky.dds"), full, CGSize(width: 1024, height: 768)),
                                     front: image(port.appendingPathComponent("ColonizationMain.dds"), full, CGSize(width: 1024, height: 768)),
                                     title: image(port.appendingPathComponent("Title.dds"), full, CGSize(width: 1024, height: 236)))]
        return art.filter { $0.value.front != nil && $0.value.title != nil }
    }
}

/// Repeatable noise, so that a scene looks the same each time it is drawn.
private struct Dice {
    var seed: UInt64
    mutating func next() -> CGFloat { seed = seed &* 6364136223846793005 &+ 1442695040888963407; return CGFloat(seed >> 40) / CGFloat(1 << 24) }
    mutating func next(_ a: CGFloat, _ b: CGFloat) -> CGFloat { a + (b - a) * next() }
}

private extension GraphicsContext {
    func gradient(_ path: Path, _ colors: [Color], _ a: CGPoint, _ b: CGPoint) { fill(path, with: .linearGradient(Gradient(colors: colors), startPoint: a, endPoint: b)) }
    func glow(_ center: CGPoint, _ radius: CGFloat, _ colors: [Color]) {
        fill(Path(ellipseIn: CGRect(x: center.x - radius, y: center.y - radius, width: 2 * radius, height: 2 * radius)), with: .radialGradient(Gradient(colors: colors), center: center, startRadius: 0, endRadius: radius))
    }
    func stars(_ n: Int, _ size: CGSize, below: CGFloat, seed: UInt64) {
        var d = Dice(seed: seed); let unit = max(size.width, size.height) / 1000
        for _ in 0..<n {
            let p = CGPoint(x: d.next() * size.width, y: d.next() * size.height * below), r = (0.35 + 1.1 * d.next() * d.next()) * max(unit, 0.6)
            fill(Path(ellipseIn: CGRect(x: p.x - r, y: p.y - r, width: 2 * r, height: 2 * r)), with: .color(.white.opacity(0.25 + 0.7 * d.next())))
        }
    }
}

/// The scene behind a game: its own title art, or this launcher's drawing of the same idea.
struct Scene: View {
    let id: String
    var art: SceneArt?

    var body: some View {
        GeometryReader { g in
            let w = g.size.width, h = g.size.height, tall = max(h, w * 0.75)
            ZStack(alignment: .topLeading) {
                if let art, let front = art.front {
                    if id == "civ4" { Globe(art: art) } else {
                        if id == "warlords" { Night() } else if let back = art.back { Image(nsImage: back).resizable().frame(width: tall / 0.75, height: tall).offset(y: -tall * 0.05) }
                        Canvas { c, size in
                            // The title is part of some pictures; the launcher places it itself.
                            if id == "bts" { c.clip(to: SceneArt.letters(size), options: .inverse) }
                            c.draw(Image(nsImage: front), in: CGRect(origin: .zero, size: size))
                            if id == "warlords" { c.blendMode = .plusLighter; c.glow(CGPoint(x: size.width * 0.63, y: size.height * 0.89), size.width * 0.17, [Color(red: 1, green: 0.52, blue: 0.12).opacity(0.75), .clear]) }
                        }.frame(width: tall / 0.75, height: tall).offset(y: shift(tall, h))
                    }
                } else {
                    switch id {
                    case "civ4": Globe()
                    case "warlords": Night(); Camp()
                    case "bts": Skyline()
                    default: Voyage()
                    }
                }
            }.frame(width: w, height: h, alignment: .topLeading).clipped()
        }
    }
    /// Which part of a 4:3 picture a wide hero shows.
    private func shift(_ tall: CGFloat, _ h: CGFloat) -> CGFloat { (h - tall) * (["warlords": 0.86, "bts": 0.10][id] ?? 0.28) }
}

/// Earth from orbit, sunlight on its rim.
struct Globe: View {
    var art: SceneArt?
    var body: some View {
        Canvas { c, size in
            let w = size.width, h = size.height, box = Path(CGRect(origin: .zero, size: size))
            c.gradient(box, [Color(red: 0.01, green: 0.01, blue: 0.04), Color(red: 0.05, green: 0.04, blue: 0.14)], .zero, CGPoint(x: w, y: h))
            if let stars = art?.back { c.draw(Image(nsImage: stars), in: CGRect(x: 0, y: -w * 0.2, width: w, height: w)) }
            c.stars(Int(w / 5), size, below: 0.9, seed: 1991)
            let r = max(w * 0.62, h * 1.1), o = CGPoint(x: w * 0.66, y: h * 0.30 + r), disc = Path(ellipseIn: CGRect(x: o.x - r, y: o.y - r, width: 2 * r, height: 2 * r))
            c.glow(o, r * 1.10, [.clear, .clear, .clear, .clear, .clear, .clear, .clear, .clear, .clear, Color(red: 0.30, green: 0.55, blue: 1).opacity(0.85), .clear])
            c.drawLayer { l in
                l.clip(to: disc)
                l.fill(disc, with: .color(Color(red: 0.02, green: 0.06, blue: 0.20)))
                if let earth = art?.front {
                    l.draw(Image(nsImage: earth), in: CGRect(x: o.x - r * 0.95, y: o.y - r * 1.42, width: r * 2.0, height: r * 2.0))
                    if let clouds = art?.clouds { l.opacity = 0.55; l.draw(Image(nsImage: clouds), in: CGRect(x: o.x - r * 1.2, y: o.y - r * 1.3, width: r * 2.4, height: r * 2.4)); l.opacity = 1 }
                } else {
                    var d = Dice(seed: 77)
                    for land in 0..<7 {                       // continents: soft-edged heaps of discs
                        var x = o.x + d.next(-0.75, 0.70) * r, y = o.y - d.next(0.25, 0.93) * r
                        l.drawLayer { m in
                            m.addFilter(.blur(radius: r * 0.006))
                            for _ in 0..<46 {
                                let s = d.next(0.02, 0.085) * r
                                m.fill(Path(ellipseIn: CGRect(x: x - s, y: y - s * 0.6, width: 2 * s, height: 1.2 * s)), with: .color(land % 3 == 0 ? Color(red: 0.42, green: 0.36, blue: 0.20) : Color(red: 0.13, green: 0.30, blue: 0.15)))
                                x += d.next(-0.075, 0.08) * r; y += d.next(-0.035, 0.04) * r
                            }
                        }
                    }
                    l.drawLayer { m in                         // clouds
                        m.addFilter(.blur(radius: r * 0.012))
                        for _ in 0..<70 { let x = o.x + d.next(-0.9, 0.9) * r, y = o.y - d.next(0.1, 1) * r, s = d.next(0.02, 0.12) * r
                            m.fill(Path(ellipseIn: CGRect(x: x - s, y: y, width: 2 * s, height: s * 0.22)), with: .color(.white.opacity(0.30))) }
                    }
                }
                // air towards the rim, night towards the lower left
                l.fill(disc, with: .radialGradient(Gradient(stops: [.init(color: .clear, location: 0.80), .init(color: Color(red: 0.35, green: 0.60, blue: 1).opacity(0.45), location: 0.95), .init(color: Color(red: 0.80, green: 0.92, blue: 1).opacity(0.95), location: 1)]), center: o, startRadius: 0, endRadius: r))
                l.gradient(disc, [Color(red: 0, green: 0.005, blue: 0.03).opacity(0.93), Color(red: 0, green: 0.01, blue: 0.05).opacity(0.38), .clear], CGPoint(x: o.x - r * 0.8, y: o.y - r * 0.1), CGPoint(x: o.x + r * 0.20, y: o.y - r * 0.85))
            }
        }
    }
}

struct Night: View {
    var body: some View {
        Canvas { c, size in
            let w = size.width, h = size.height
            c.gradient(Path(CGRect(origin: .zero, size: size)), [Color(red: 0.03, green: 0.04, blue: 0.12), Color(red: 0.11, green: 0.14, blue: 0.32), Color(red: 0.30, green: 0.24, blue: 0.38)], .zero, CGPoint(x: 0, y: h))
            c.stars(Int(w / 7), size, below: 0.6, seed: 1206)
            let m = CGPoint(x: w * 0.88, y: h * 0.20), r = min(w, h * 2) * 0.030
            c.glow(m, r * 6, [Color(red: 0.72, green: 0.78, blue: 1).opacity(0.42), .clear])
            c.gradient(Path(ellipseIn: CGRect(x: m.x - r, y: m.y - r, width: 2 * r, height: 2 * r)), [.white, Color(red: 0.76, green: 0.80, blue: 0.92)], CGPoint(x: m.x - r, y: m.y - r), CGPoint(x: m.x + r, y: m.y + r))
        }
    }
}

/// Tents, banners and spears round a fire.
struct Camp: View {
    var body: some View {
        Canvas { c, size in
            let w = size.width, h = size.height; var d = Dice(seed: 44)
            for (k, y) in [0.62, 0.72, 0.84].enumerated() {
                var p = Path(); p.move(to: CGPoint(x: 0, y: h))
                for x in stride(from: 0.0, through: 1.02, by: 0.02) { p.addLine(to: CGPoint(x: x * w, y: h * (y + 0.05 * sin(x * (5 + Double(k) * 2) + Double(k) * 1.8) + 0.008 * Double(d.next())))) }
                p.addLine(to: CGPoint(x: w * 1.02, y: h)); p.closeSubpath()
                c.fill(p, with: .color([Color(red: 0.16, green: 0.15, blue: 0.29), Color(red: 0.09, green: 0.08, blue: 0.18), Color(red: 0.045, green: 0.035, blue: 0.08)][k]))
                if k == 1 {                                  // an army's spears against the sky
                    for _ in 0..<Int(max(20, w / 11)) { let x = d.next(0.30, 1) * w, b = h * (0.76 + 0.04 * sin(x / w * 7)), t = b - h * d.next(0.12, 0.20)
                        c.stroke(Path { q in q.move(to: CGPoint(x: x, y: b)); q.addLine(to: CGPoint(x: x + h * 0.006, y: t)) }, with: .color(Color(red: 0.07, green: 0.06, blue: 0.14)), lineWidth: max(0.6, h * 0.004))
                        c.fill(Path(ellipseIn: CGRect(x: x - h * 0.012, y: b - h * 0.055, width: h * 0.026, height: h * 0.034)), with: .color(Color(red: 0.07, green: 0.06, blue: 0.14))) }
                }
            }
            let fire = CGPoint(x: w * 0.62, y: h * 0.90)
            for (x, s) in [(0.80, 0.95), (0.93, 1.3), (0.47, 0.7)] {
                let b = h * 0.93, half = h * 0.17 * s, top = b - h * 0.30 * s, cx = x * w
                let tent = Path { q in q.move(to: CGPoint(x: cx - half, y: b)); q.addQuadCurve(to: CGPoint(x: cx, y: top), control: CGPoint(x: cx - half * 0.30, y: b - h * 0.12 * s)); q.addQuadCurve(to: CGPoint(x: cx + half, y: b), control: CGPoint(x: cx + half * 0.30, y: b - h * 0.12 * s)); q.closeSubpath() }
                let lit = cx > fire.x
                c.gradient(tent, [Color(red: 0.70, green: 0.24, blue: 0.13), Color(red: 0.14, green: 0.05, blue: 0.10)], CGPoint(x: lit ? cx - half : cx + half, y: b), CGPoint(x: lit ? cx + half * 0.7 : cx - half * 0.7, y: top))
                c.stroke(Path { q in q.move(to: CGPoint(x: cx, y: top)); q.addLine(to: CGPoint(x: cx, y: top - h * 0.11 * s)) }, with: .color(.black), lineWidth: max(0.8, h * 0.006))
                c.fill(Path { q in q.move(to: CGPoint(x: cx, y: top - h * 0.11 * s)); q.addQuadCurve(to: CGPoint(x: cx + h * 0.11 * s, y: top - h * 0.08 * s), control: CGPoint(x: cx + h * 0.05 * s, y: top - h * 0.13 * s)); q.addLine(to: CGPoint(x: cx, y: top - h * 0.045 * s)); q.closeSubpath() }, with: .color(Color(red: 0.72, green: 0.16, blue: 0.11)))
            }
            c.blendMode = .plusLighter
            c.glow(fire, h * 0.62, [Color(red: 1, green: 0.50, blue: 0.14).opacity(0.62), Color(red: 1, green: 0.3, blue: 0.05).opacity(0.16), .clear])
            c.blendMode = .normal
            for k in 0..<26 { let s = d.next(0.02, 0.055) * h * (k < 14 ? 1 : 0.62), x = fire.x + d.next(-0.045, 0.045) * h
                c.fill(Path { q in q.move(to: CGPoint(x: x - s * 0.4, y: fire.y)); q.addQuadCurve(to: CGPoint(x: x, y: fire.y - s * 2.6), control: CGPoint(x: x - s * 0.7, y: fire.y - s)); q.addQuadCurve(to: CGPoint(x: x + s * 0.4, y: fire.y), control: CGPoint(x: x + s * 0.7, y: fire.y - s)) }, with: .color(k < 14 ? Color(red: 0.95, green: 0.34, blue: 0.08).opacity(0.55) : Color(red: 1, green: 0.80, blue: 0.36).opacity(0.75))) }
            for _ in 0..<40 { let x = fire.x + d.next(-0.16, 0.20) * h, y = fire.y - d.next(0.1, 0.65) * h; c.fill(Path(ellipseIn: CGRect(x: x, y: y, width: h * 0.006, height: h * 0.006)), with: .color(Color(red: 1, green: 0.62, blue: 0.25).opacity(0.8))) }
        }
    }
}

/// A renaissance city at sunset.
struct Skyline: View {
    var body: some View {
        Canvas { c, size in
            let w = size.width, h = size.height; var d = Dice(seed: 1436)
            c.gradient(Path(CGRect(origin: .zero, size: size)), [Color(red: 0.22, green: 0.20, blue: 0.40), Color(red: 0.72, green: 0.38, blue: 0.40), Color(red: 1.0, green: 0.72, blue: 0.40), Color(red: 1.0, green: 0.88, blue: 0.62)], .zero, CGPoint(x: 0, y: h * 0.85))
            c.glow(CGPoint(x: w * 0.60, y: h * 0.74), h * 0.95, [Color(red: 1, green: 0.95, blue: 0.75).opacity(0.95), Color(red: 1, green: 0.8, blue: 0.45).opacity(0.30), .clear])
            c.drawLayer { l in
                l.addFilter(.blur(radius: h * 0.012))
                for _ in 0..<60 { let y = d.next(0.04, 0.62), s = d.next(0.03, 0.15) * w
                    l.fill(Path(ellipseIn: CGRect(x: d.next(-0.1, 1) * w, y: y * h, width: 2 * s, height: h * d.next(0.012, 0.04))), with: .color((y < 0.3 ? Color(red: 0.95, green: 0.55, blue: 0.45) : Color(red: 1, green: 0.86, blue: 0.62)).opacity(0.38))) }
            }
            for (k, y) in [0.80, 0.90].enumerated() {        // roofs
                let ink = [Color(red: 0.56, green: 0.28, blue: 0.27), Color(red: 0.22, green: 0.11, blue: 0.16)][k]
                var x = -0.02 * w
                while x < w { let a = d.next(0.05, 0.14) * h, t = (CGFloat(y) - d.next(0, 0.05)) * h
                    c.fill(Path { q in q.move(to: CGPoint(x: x, y: h)); q.addLine(to: CGPoint(x: x, y: t)); q.addLine(to: CGPoint(x: x + a / 2, y: t - a * 0.30)); q.addLine(to: CGPoint(x: x + a, y: t)); q.addLine(to: CGPoint(x: x + a, y: h)) }, with: .color(ink))
                    if k == 0, d.next() > 0.86 { c.fill(Path(CGRect(x: x + a * 0.3, y: t - h * 0.17, width: a * 0.3, height: h * 0.3)), with: .color(ink)); c.fill(Path { q in q.move(to: CGPoint(x: x + a * 0.25, y: t - h * 0.17)); q.addLine(to: CGPoint(x: x + a * 0.45, y: t - h * 0.25)); q.addLine(to: CGPoint(x: x + a * 0.65, y: t - h * 0.17)) }, with: .color(ink)) }
                    x += a * 0.93 }
                if k == 0 {                                 // the dome
                    let o = CGPoint(x: w * 0.78, y: h * 0.62), r = h * 0.27, dark = Color(red: 0.36, green: 0.14, blue: 0.13), light = Color(red: 0.86, green: 0.42, blue: 0.22)
                    let dome = Path { q in q.move(to: CGPoint(x: o.x - r, y: o.y)); q.addCurve(to: CGPoint(x: o.x, y: o.y - r * 1.22), control1: CGPoint(x: o.x - r, y: o.y - r * 0.68), control2: CGPoint(x: o.x - r * 0.52, y: o.y - r * 1.12)); q.addCurve(to: CGPoint(x: o.x + r, y: o.y), control1: CGPoint(x: o.x + r * 0.52, y: o.y - r * 1.12), control2: CGPoint(x: o.x + r, y: o.y - r * 0.68)); q.closeSubpath() }
                    c.gradient(dome, [light, dark], CGPoint(x: o.x - r, y: o.y - r), CGPoint(x: o.x + r, y: o.y))
                    for s in [-0.62, -0.22, 0.22, 0.62] { c.stroke(Path { q in q.move(to: CGPoint(x: o.x + r * s, y: o.y)); q.addQuadCurve(to: CGPoint(x: o.x, y: o.y - r * 1.22), control: CGPoint(x: o.x + r * s * 0.95, y: o.y - r * 0.85)) }, with: .color(Color(red: 1, green: 0.88, blue: 0.70).opacity(0.75)), lineWidth: max(0.8, h * 0.008)) }
                    let stone = [Color(red: 0.98, green: 0.84, blue: 0.64), Color(red: 0.52, green: 0.32, blue: 0.27)]
                    c.gradient(Path(CGRect(x: o.x - r * 1.05, y: o.y, width: r * 2.1, height: h * 0.40)), stone, CGPoint(x: o.x - r, y: o.y), CGPoint(x: o.x + r, y: o.y))
                    for s in [-0.66, 0.0, 0.66] { c.fill(Path(ellipseIn: CGRect(x: o.x + r * s - r * 0.13, y: o.y + h * 0.035, width: r * 0.26, height: r * 0.26)), with: .color(dark)) }
                    c.fill(Path(CGRect(x: o.x - r * 1.09, y: o.y - h * 0.012, width: r * 2.18, height: h * 0.022)), with: .color(Color(red: 0.70, green: 0.46, blue: 0.34)))
                    c.gradient(Path(CGRect(x: o.x - r * 0.12, y: o.y - r * 1.46, width: r * 0.24, height: r * 0.28)), stone, CGPoint(x: o.x - r * 0.12, y: 0), CGPoint(x: o.x + r * 0.12, y: 0))
                    c.fill(Path { q in q.move(to: CGPoint(x: o.x - r * 0.15, y: o.y - r * 1.46)); q.addLine(to: CGPoint(x: o.x, y: o.y - r * 1.76)); q.addLine(to: CGPoint(x: o.x + r * 0.15, y: o.y - r * 1.46)) }, with: .color(dark))
                    c.fill(Path(ellipseIn: CGRect(x: o.x - r * 0.045, y: o.y - r * 1.84, width: r * 0.09, height: r * 0.09)), with: .color(Palette.gold))
                }
            }
        }
    }
}

/// A ship nearing a new coast.
struct Voyage: View {
    var body: some View {
        Canvas { c, size in
            let w = size.width, h = size.height; var d = Dice(seed: 1607)
            c.gradient(Path(CGRect(origin: .zero, size: size)), [Color(red: 0.14, green: 0.36, blue: 0.46), Color(red: 0.55, green: 0.73, blue: 0.70), Color(red: 1, green: 0.88, blue: 0.64)], .zero, CGPoint(x: 0, y: h * 0.70))
            c.glow(CGPoint(x: w * 0.52, y: h * 0.66), h * 0.9, [Color(red: 1, green: 0.95, blue: 0.76).opacity(0.9), .clear])
            c.drawLayer { l in l.addFilter(.blur(radius: h * 0.02)); for _ in 0..<40 { let s = d.next(0.03, 0.13) * w; l.fill(Path(ellipseIn: CGRect(x: d.next(-0.1, 1) * w, y: d.next(0.05, 0.52) * h, width: 2 * s, height: h * d.next(0.03, 0.09))), with: .color(.white.opacity(0.26))) } }
            c.fill(Path { q in q.move(to: CGPoint(x: w * 0.42, y: h * 0.71)); for k in 0...30 { let t = Double(k) / 30; q.addLine(to: CGPoint(x: w * (0.42 + 0.60 * t), y: h * (0.70 - 0.13 * sin(t * 2.6) - 0.020 * sin(t * 23) * t))) }; q.addLine(to: CGPoint(x: w * 1.02, y: h * 0.72)) }, with: .color(Color(red: 0.28, green: 0.47, blue: 0.45)))
            let sea = Path(CGRect(x: 0, y: h * 0.70, width: w, height: h * 0.30))
            c.gradient(sea, [Color(red: 0.62, green: 0.74, blue: 0.62), Color(red: 0.08, green: 0.34, blue: 0.40), Color(red: 0.02, green: 0.13, blue: 0.19)], CGPoint(x: 0, y: h * 0.70), CGPoint(x: 0, y: h))
            let o = CGPoint(x: w * 0.78, y: h * 0.82), s = h * 0.40, wood = Color(red: 0.24, green: 0.11, blue: 0.06)
            func at(_ x: CGFloat, _ y: CGFloat) -> CGPoint { CGPoint(x: o.x + x * s, y: o.y + y * s) }
            for (x, top) in [(-0.42, -1.36), (0.04, -1.62), (0.46, -1.22)] as [(CGFloat, CGFloat)] {
                c.stroke(Path { q in q.move(to: at(x, 0)); q.addLine(to: at(x, top)) }, with: .color(wood), lineWidth: max(1, s * 0.022))
                for (a, b, half) in [(0.10, 0.40, 0.17), (0.44, 0.86, 0.23)] as [(CGFloat, CGFloat, CGFloat)] {
                    let y0 = top + a * 1.0, y1 = top + b * 1.0
                    let sail = Path { q in q.move(to: at(x - half * 0.80, y0)); q.addLine(to: at(x + half * 0.80, y0)); q.addQuadCurve(to: at(x + half, y1), control: at(x + half * 1.42, (y0 + y1) / 2)); q.addQuadCurve(to: at(x - half, y1), control: at(x + 0.05, y1 - 0.08)); q.addQuadCurve(to: at(x - half * 0.80, y0), control: at(x - half * 0.50, (y0 + y1) / 2)) }
                    c.gradient(sail, [Color(red: 1, green: 0.96, blue: 0.84), Color(red: 0.78, green: 0.62, blue: 0.42)], at(x - half, y0), at(x + half * 1.2, y1))
                }
                c.fill(Path { q in q.move(to: at(x, top)); q.addQuadCurve(to: at(x + 0.20, top + 0.02), control: at(x + 0.1, top - 0.05)); q.addLine(to: at(x, top + 0.075)) }, with: .color(Color(red: 0.72, green: 0.16, blue: 0.12)))
            }
            let hull = Path { q in q.move(to: at(-0.86, -0.34)); q.addLine(to: at(-0.52, -0.30)); q.addQuadCurve(to: at(0.52, -0.16), control: at(0, -0.08)); q.addLine(to: at(0.92, -0.26)); q.addQuadCurve(to: at(0.56, 0.17), control: at(0.80, 0.10)); q.addLine(to: at(-0.62, 0.17)); q.addQuadCurve(to: at(-0.86, -0.34), control: at(-0.82, 0.02)) }
            c.gradient(hull, [Color(red: 0.62, green: 0.32, blue: 0.14), wood], at(-0.6, -0.3), at(0.4, 0.2))
            c.stroke(Path { q in q.move(to: at(-0.82, -0.16)); q.addQuadCurve(to: at(0.80, -0.10), control: at(0, 0.05)) }, with: .color(Palette.gold.opacity(0.85)), lineWidth: max(0.8, s * 0.018))
            c.stroke(Path { q in q.move(to: at(0.86, -0.26)); q.addLine(to: at(1.26, -0.52)) }, with: .color(wood), lineWidth: max(1, s * 0.024))
            for _ in 0..<Int(max(60, w / 5)) { let y = d.next(0.715, 1), x = d.next() * w, l = d.next(0.008, 0.045) * w * (y - 0.55) * 2
                c.stroke(Path { q in q.move(to: CGPoint(x: x, y: y * h)); q.addQuadCurve(to: CGPoint(x: x + l, y: y * h), control: CGPoint(x: x + l / 2, y: y * h - h * 0.008)) }, with: .color((d.next() > 0.45 ? Color(red: 1, green: 0.93, blue: 0.74) : Color(red: 0.03, green: 0.20, blue: 0.27)).opacity(0.42)), lineWidth: max(0.6, h * 0.004)) }
        }
    }
}

/// A game's name: the real title when the player's files are there, else plain capitals.
struct Lettering: View {
    let title: Title
    var art: SceneArt?
    let width: CGFloat
    var body: some View {
        if let picture = art?.title {
            Image(nsImage: picture).resizable().interpolation(.high).scaledToFit().frame(width: width, alignment: .leading)
                .shadow(color: .black.opacity(0.55), radius: 9, y: 3).accessibilityLabel(title.name)
        } else {
            VStack(alignment: .leading, spacing: width * 0.004) {
                if title.id != "civ4" { Text("CIVILIZATION IV").font(.custom("Palatino-Bold", size: width * 0.052)).tracking(width * 0.014).foregroundStyle(Palette.pale) }
                Text(title.short.uppercased()).font(.custom("Palatino-Bold", size: width * (title.id == "bts" ? 0.098 : 0.118))).tracking(width * 0.004).lineLimit(1).fixedSize()
                    .foregroundStyle(LinearGradient(colors: [Palette.pale, Palette.gold, Palette.bronze], startPoint: .top, endPoint: .bottom))
            }.shadow(color: .black.opacity(0.8), radius: 1, x: 1, y: 2).shadow(color: .black.opacity(0.5), radius: 10).accessibilityElement(children: .ignore).accessibilityLabel(title.name)
        }
    }
}

struct Laurel: View {
    var body: some View {
        Canvas { c, size in
            let s = size.width, o = CGPoint(x: s / 2, y: s / 2), r = s * 0.40
            for side in [-1.0, 1.0] {
                c.stroke(Path { q in for k in 0...40 { let a = (0.06 + 0.80 * Double(k) / 40) * .pi, p = CGPoint(x: o.x + side * r * sin(a), y: o.y + r * cos(a)); k == 0 ? q.move(to: p) : q.addLine(to: p) } }, with: .color(Palette.bronze), lineWidth: s * 0.012)
                for k in 0..<15 {
                    let a = (0.08 + 0.80 * Double(k) / 15) * .pi, p = CGPoint(x: o.x + side * r * sin(a), y: o.y + r * cos(a)), l = s * (0.135 - 0.0028 * Double(k))
                    for lean in [-0.62, 0.62] {
                        let t = atan2(-sin(a), side * cos(a)) + lean, e = CGPoint(x: p.x + l * cos(t), y: p.y + l * sin(t)), n = CGPoint(x: -sin(t) * l * 0.25, y: cos(t) * l * 0.25), m = CGPoint(x: (p.x + e.x) / 2, y: (p.y + e.y) / 2)
                        let leaf = Path { q in q.move(to: p); q.addQuadCurve(to: e, control: CGPoint(x: m.x + n.x, y: m.y + n.y)); q.addQuadCurve(to: p, control: CGPoint(x: m.x - n.x, y: m.y - n.y)) }
                        c.gradient(leaf, [Palette.pale, Palette.gold, Palette.bronze], CGPoint(x: m.x, y: m.y - l * 0.4), CGPoint(x: m.x, y: m.y + l * 0.45))
                    }
                }
            }
        }.aspectRatio(1, contentMode: .fit)
    }
}

/// The launcher's icon: a globe in a golden wreath.
struct AppMark: View {
    var body: some View {
        GeometryReader { g in
            let s = g.size.width
            ZStack {
                Globe().frame(width: s, height: s).scaleEffect(1.25)
                LinearGradient(colors: [.black.opacity(0.10), .black.opacity(0.45)], startPoint: .top, endPoint: .bottom)
                Laurel().frame(width: s * 0.90, height: s * 0.90).shadow(color: .black.opacity(0.7), radius: s * 0.02, y: s * 0.012)
                Text("IV").font(.custom("Palatino-Bold", size: s * 0.40)).foregroundStyle(LinearGradient(colors: [.white, Palette.pale, Palette.gold, Palette.bronze], startPoint: .top, endPoint: .bottom))
                    .shadow(color: .black.opacity(0.85), radius: s * 0.012, y: s * 0.012).offset(y: s * 0.01)
            }.frame(width: s, height: s).clipShape(RoundedRectangle(cornerRadius: s * 0.225, style: .continuous))
                .overlay(RoundedRectangle(cornerRadius: s * 0.225, style: .continuous).strokeBorder(LinearGradient(colors: [Palette.pale.opacity(0.8), Palette.bronze.opacity(0.5)], startPoint: .top, endPoint: .bottom), lineWidth: s * 0.012))
        }
    }
}

/// A finished game's icon, from its own title art.
struct GameIcon: View {
    let title: Title
    var art: SceneArt?
    var body: some View {
        GeometryReader { g in
            let s = g.size.width
            ZStack(alignment: .top) {
                Scene(id: title.id, art: art).frame(width: s * 1.34, height: s).frame(width: s, height: s, alignment: title.id == "bts" ? .leading : title.id == "warlords" ? .trailing : .center)
                Lettering(title: title, art: art, width: s * 0.90).padding(.top, s * 0.07)
            }.frame(width: s, height: s).clipShape(RoundedRectangle(cornerRadius: s * 0.225, style: .continuous))
                .overlay(RoundedRectangle(cornerRadius: s * 0.225, style: .continuous).strokeBorder(Palette.gold.opacity(0.8), lineWidth: s * 0.012))
        }
    }
}
