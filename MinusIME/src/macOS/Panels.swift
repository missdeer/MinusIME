import AppKit
import CoreImage
import CoreText
import ImageIO
import MetalKit

private final class Art {
    let source: CGImageSource
    let count: Int
    let delay: Double
    // Reuse decoded animation frames while the texture cache retains them.
    private lazy var frames = NSMapTable<NSNumber, NSImage>.strongToWeakObjects()
    var current: Int = -1
    var cached: NSImage?
    let key: UInt32?
    init?(_ url: URL, key: String?) {
        guard let source = CGImageSourceCreateWithURL(url as CFURL, nil),
            let info = CGImageSourceCopyPropertiesAtIndex(source, 0, nil) as? [String: Any],
            let width = info[kCGImagePropertyPixelWidth as String] as? Int,
            let height = info[kCGImagePropertyPixelHeight as String] as? Int,
            (1...4096).contains(width), (1...4096).contains(height), width * height <= 4_194_304
        else { return nil }
        if url.lastPathComponent.hasPrefix("icon-") {
            // Some skins supply a fully transparent icon to hide a control.
            guard width >= 4, height >= 4, let image = CGImageSourceCreateImageAtIndex(source, 0, nil),
                let alpha = CGContext(
                    data: nil, width: 16, height: 16, bitsPerComponent: 8, bytesPerRow: 64,
                    space: CGColorSpaceCreateDeviceRGB(),
                    bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue), let data = alpha.data
            else { return nil }
            alpha.draw(image, in: CGRect(x: 0, y: 0, width: 16, height: 16))
            let pixels = UnsafeRawBufferPointer(start: data, count: 1024)
            guard stride(from: 3, to: 1024, by: 4).filter({ pixels[$0] > 40 }).count >= 6 else { return nil }
        }
        self.source = source
        self.key = key.flatMap { UInt32($0, radix: 16) }
        let png = info[kCGImagePropertyPNGDictionary as String] as? [String: Any]
        let frames = CGImageSourceGetCount(source)
        count = frames <= 128 && frames * width * height <= 16_777_216 ? frames : 1
        delay = min(10, max(0.04, png?[kCGImagePropertyAPNGDelayTime as String] as? Double ?? 0.1))
    }
    func frame(_ time: Double) -> NSImage? {
        let index = Int(time / delay) % count
        if index == current { return cached }
        if count > 1, let frame = frames.object(forKey: NSNumber(value: index)) {
            cached = frame
            current = index
            return frame
        }
        guard var image = CGImageSourceCreateImageAtIndex(source, index, nil) else { return nil }
        if let key, image.bitsPerComponent == 8, image.colorSpace?.model == .rgb {
            let rgb = [16, 8, 0].flatMap { shift -> [CGFloat] in
                let c = CGFloat((key >> shift) & 255)
                return [c, c]
            }
            image = image.copy(maskingColorComponents: rgb) ?? image
        }
        current = index
        cached = NSImage(cgImage: image, size: NSSize(width: image.width, height: image.height))
        if count > 1 { frames.setObject(cached, forKey: NSNumber(value: index)) }
        return cached
    }
}

final class Skin {
    static var current = Skin(
        folder: imeDefaults.string(forKey: "skin").map {
            support.appendingPathComponent("skins").appendingPathComponent($0)
        })
    let folder: URL?
    var sections = [String: [String: String]]()
    private var images = [String: Art]()
    private var missing = Set<String>()
    private var bitmaps = [String: NSImage]()
    var missingFonts: [String] {
        let fonts = sections.values.flatMap { $0.filter { $0.key.hasSuffix("font") }.values }
        return Set(fonts.filter { !$0.isEmpty && NSFont(name: $0, size: 14) == nil }).sorted()
    }
    // Expand the near-white end of pale SKN gradients before caching. Work on
    // straight BGRA so the skin's own opacity survives on both light and dark hosts.
    private func enhanceCandidateGradient(_ data: inout Data, name: String, width: Int, height: Int) {
        guard name == "candidate-fill" || name == "horizontal" || name == "vertical" else { return }
        let inset = values(name, "fill_insets", [0, 0, 0, 0]).map { max(0, Int($0)) }
        let right = width - inset[2]
        let bottom = height - inset[3]
        guard inset[0] < right, inset[1] < bottom else { return }
        data.withUnsafeMutableBytes { (pixels: UnsafeMutableRawBufferPointer) in
            for y in inset[1]..<bottom {
                for x in inset[0]..<right {
                    let i = (y * width + x) * 4
                    guard pixels[i + 3] != 0 else { continue }
                    let minChannel = Int(min(pixels[i], pixels[i + 1], pixels[i + 2]))
                    guard minChannel > 192 else { continue }
                    // Fade in the contrast boost over the top quarter of the tonal range.
                    let strength = min(32, minChannel - 192)
                    for c in i..<(i + 3) {
                        pixels[c] -= UInt8(((255 - Int(pixels[c])) * strength + 32) / 64)
                    }
                }
            }
        }
    }
    private func bitmap(_ url: URL) -> NSImage? {
        guard let size = try? String(contentsOf: url.appendingPathExtension("size"), encoding: .utf8) else {
            return nil
        }
        let dims = size.split(separator: ",").compactMap { Int($0) }
        guard dims.count == 2, dims.allSatisfy({ (1...2048).contains($0) }),
            var data = try? Data(contentsOf: url.appendingPathExtension("bgra")), data.count == dims[0] * dims[1] * 4
        else { return nil }
        enhanceCandidateGradient(&data, name: url.lastPathComponent, width: dims[0], height: dims[1])
        guard let provider = CGDataProvider(data: data as CFData),
            let image = CGImage(
                width: dims[0], height: dims[1], bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: dims[0] * 4,
                space: CGColorSpaceCreateDeviceRGB(),
                bitmapInfo: CGBitmapInfo(
                    rawValue: CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.first.rawValue),
                provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
        else { return nil }
        return NSImage(cgImage: image, size: NSSize(width: dims[0], height: dims[1]))
    }
    init(folder: URL?) {
        self.folder = folder
        guard let folder, let text = try? String(contentsOf: folder.appendingPathComponent("skin.ini"), encoding: .utf8)
        else { return }
        var section = ""
        for line in text.split(whereSeparator: { $0.isNewline }) {
            let line = line.trimmingCharacters(in: CharacterSet(charactersIn: "\u{feff}"))
            if line.hasPrefix("[") && line.hasSuffix("]") {
                section = String(line.dropFirst().dropLast())
                continue
            }
            if let split = line.firstIndex(of: "=") {
                sections[section, default: [:]][String(line[..<split])] = String(line[line.index(after: split)...])
            }
        }
    }
    var name: String { sections["skin"]?["name"] ?? "默认皮肤" }
    func animated(_ section: String) -> Bool { images.contains { $0.key.hasPrefix(section) && $0.value.count > 1 } }
    func image(_ name: String, section: String, time: Double) -> NSImage? {
        guard let folder, !missing.contains(name) else { return nil }
        if let cached = bitmaps[name] { return cached }
        if images[name] == nil {
            if sections["skin"]?["source"] == "skn", let image = bitmap(folder.appendingPathComponent(name)) {
                bitmaps[name] = image
                return image
            }
            guard let art = Art(folder.appendingPathComponent(name), key: sections[section]?["key"]) else {
                missing.insert(name)
                return nil
            }
            images[name] = art
        }
        return images[name]?.frame(time)
    }
    func values(_ section: String, _ key: String, _ fallback: [CGFloat]) -> [CGFloat] {
        guard let value = sections[section]?[key] else { return fallback }
        let nums = value.split(separator: ",").compactMap { Int($0) }.map { CGFloat(max(-2048, min(2048, $0))) }
        return nums.count == fallback.count ? nums : fallback
    }
    func color(_ section: String, _ key: String, _ fallback: NSColor) -> NSColor {
        guard let text = sections[section]?[key], let n = UInt32(text, radix: 16) else { return fallback }
        return NSColor(
            srgbRed: CGFloat((n >> 16) & 255) / 255, green: CGFloat((n >> 8) & 255) / 255, blue: CGFloat(n & 255) / 255,
            alpha: text.count == 8 ? CGFloat(n >> 24) / 255 : 1)
    }
    func font(_ section: String, code: Bool, size: CGFloat, latin: Bool = false, scale: CGFloat = 1) -> NSFont {
        let style = sections[section] ?? [:]
        let source = sections["skin"]?["source"]
        var prefixes = [""]
        if code { prefixes.append("code_") }
        if latin {
            if code && ["font", "size", "bold"].contains(where: { style["code_latin_" + $0] != nil }) {
                prefixes.append("code_latin_")
            } else {
                prefixes = ["", "latin_"]
            }
        }
        var family = ""
        var points = size
        var bold = false
        for prefix in prefixes {
            if let value = style[prefix + "font"], !value.isEmpty { family = value }
            if let value = Int(style[prefix + "size"] ?? ""), value > 0 {
                if source == "bps" {
                    points = CGFloat(min(48, max(12, value)))
                } else if value < 33 && value >= (source == "qpys" ? 6 : 9) {
                    points = CGFloat(value) * (source == "qpys" ? 96.0 / 72 : 1)
                }
            }
            if let value = style[prefix + "bold"] { bold = value == "1" }
        }
        let font = NSFont(name: family, size: points * scale) ?? NSFont.systemFont(ofSize: points * scale)
        return bold ? NSFontManager.shared.convert(font, toHaveTrait: .boldFontMask) : font
    }
    func background(_ section: String, _ bounds: NSRect, _ time: Double, pass: PanelPass? = nil) {
        if let bg = image(section, section: section, time: time) {
            var cuts = values(section, "slice", [0, 0, 0, 0]).map { max(0, $0) }
            if sections["skin"]?["source"] == "bps", sections[section]?["slice"] != nil {
                let delta: CGFloat = section == "status" ? 0 : 1
                cuts[0] = min(bg.size.width - 1, cuts[0] + delta)
                cuts[1] = min(bg.size.height - 1, cuts[1] + delta)
                cuts[2] = max(0, bg.size.width - max(cuts[0] + 1, cuts[2] - delta))
                cuts[3] = max(0, bg.size.height - max(cuts[1] + 1, cuts[3] - delta))
            }
            // Insets in the source files are measured from the top left.
            // AppKit source rectangles use a bottom-left origin, even in a flipped view.
            let source = bg.size
            let left = min(cuts[0], source.width - 1, bounds.width - 1)
            let right = min(cuts[2], source.width - left - 1, bounds.width - left - 1)
            let top = min(cuts[1], source.height - 1, bounds.height - 1)
            let bottom = min(cuts[3], source.height - top - 1, bounds.height - top - 1)
            let sx: [CGFloat] = [0, left, source.width - right, source.width]
            let sy: [CGFloat] = [0, top, source.height - bottom, source.height]
            let dx: [CGFloat] = [0, left, bounds.width - right, bounds.width]
            let dy: [CGFloat] = [0, top, bounds.height - bottom, bounds.height]
            if sections[section]?["fill"] != nil && bitmaps[section] == nil {
                let fill = color(section, "fill", .clear)
                if let pass {
                    pass.fill(bounds, fill)
                } else {
                    fill.setFill()
                    bounds.fill()
                }
            }
            for j in 0...2 where dy[j + 1] > dy[j] {
                for i in 0...2 where dx[i + 1] > dx[i] {
                    let src = NSRect(
                        x: sx[i], y: source.height - sy[j + 1], width: sx[i + 1] - sx[i], height: sy[j + 1] - sy[j])
                    let dest = NSRect(x: dx[i], y: dy[j], width: dx[i + 1] - dx[i], height: dy[j + 1] - dy[j])
                    let tileX = i == 1 && sections[section]?["tile_x"] == "1" && src.width > 1
                    let tileY = j == 1 && sections[section]?["tile_y"] == "1" && src.height > 1
                    let stepX = tileX ? src.width : dest.width
                    let stepY = tileY ? src.height : dest.height
                    let tile = (dest.width / stepX) * (dest.height / stepY) < 1024
                    if let pass {
                        let source = NSRect(x: sx[i], y: sy[j], width: src.width, height: src.height)
                        pass.image(
                            bg, in: dest, source: source, repeatX: tile ? dest.width / stepX : 1,
                            repeatY: tile ? dest.height / stepY : 1)
                        continue
                    }
                    NSGraphicsContext.saveGraphicsState()
                    dest.clip()
                    if tile {
                        for y in stride(from: dest.minY, to: dest.maxY, by: stepY) {
                            for x in stride(from: dest.minX, to: dest.maxX, by: stepX) {
                                bg.draw(
                                    in: NSRect(x: x, y: y, width: stepX, height: stepY), from: src,
                                    operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
                            }
                        }
                    } else {
                        bg.draw(
                            in: dest, from: src, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
                    }
                    NSGraphicsContext.restoreGraphicsState()
                }
            }
        } else if let pass {
            pass.fill(bounds, .windowBackgroundColor, radius: 9)
            pass.fill(bounds, .separatorColor, radius: 9, border: 0.5)
        } else {
            let fallback = NSBezierPath(roundedRect: bounds, xRadius: 9, yRadius: 9)
            NSColor.windowBackgroundColor.setFill()
            fallback.fill()
            NSColor.separatorColor.setStroke()
            fallback.stroke()
        }
        for i in 0..<16 {
            let key = "overlay\(i)"
            guard sections[section]?[key] != nil, let img = image(section + "-" + key, section: section, time: time)
            else { continue }
            if sections["skin"]?["source"] == "ssf" && section != "status"
                && (images[section + "-" + key]?.count ?? 1) == 1
            {
                continue
            }
            let spec = values(section, key, [0, 0, 0, 0, 0])
            let w = spec[3] > 0 ? spec[3] : img.size.width
            let h = spec[4] > 0 ? spec[4] : img.size.height
            let anchor = Int(spec[0])
            let x = (bounds.width - w) * CGFloat(anchor / 3) / 2 + (anchor / 3 == 2 ? -spec[1] : spec[1])
            let y = (bounds.height - h) * CGFloat(anchor % 3) / 2 + (anchor % 3 == 2 ? -spec[2] : spec[2])
            let box = NSRect(x: x, y: y, width: w, height: h)
            if let pass {
                pass.image(img, in: box)
            } else {
                img.draw(in: box, from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
            }
        }
    }
}

// Use the same layout for the Metal drawable and the software reference renderer.
final class Surface: MTKView {
    static let gpu = MTLCreateSystemDefaultDevice()
    static let renderer = gpu.flatMap(PanelRenderer.init)
    private static let fallback = gpu.map { CIContext(mtlDevice: $0) }
    private var nativeRendering: Bool?
    private static let fallbackQueue = gpu?.makeCommandQueue()
    var paint: ((NSRect, Double, PanelPass?) -> Void)?
    var hit: ((NSPoint) -> Void)?
    var status = false
    var section = "status"
    var animated: (() -> Bool)?
    var hover: NSPoint?
    var pressed = false
    override var isFlipped: Bool { true }
    init() {
        super.init(frame: NSRect(x: 0, y: 0, width: 1, height: 1), device: Self.gpu)
        framebufferOnly = false
        layer?.isOpaque = false
        isPaused = true
        enableSetNeedsDisplay = true
        preferredFramesPerSecond = 25
        addTrackingArea(
            NSTrackingArea(
                rect: .zero, options: [.activeAlways, .inVisibleRect, .mouseMoved, .mouseEnteredAndExited], owner: self,
                userInfo: nil))
    }
    required init(coder: NSCoder) { fatalError() }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func mouseMoved(with event: NSEvent) {
        hover = convert(event.locationInWindow, from: nil)
        needsDisplay = true
    }
    override func mouseExited(with event: NSEvent) {
        hover = nil
        needsDisplay = true
    }
    override func mouseDown(with event: NSEvent) {
        let point = convert(event.locationInWindow, from: nil)
        if status {
            pressed = true
            hover = point
            needsDisplay = true
            defer {
                pressed = false
                needsDisplay = true
            }
            while let next = window?.nextEvent(matching: [.leftMouseDragged, .leftMouseUp]) {
                if next.type == .leftMouseDragged {
                    window?.performDrag(with: event)
                    return
                }
                break
            }
        }
        hit?(point)
    }
    override func rightMouseDown(with event: NSEvent) {
        if let menu = InputSession.active?.buildMenu() { NSMenu.popUpContextMenu(menu, with: event, for: self) }
    }
    func renderFrame(time: Double = ProcessInfo.processInfo.systemUptime) -> CGImage? {
        let scale = window?.backingScaleFactor ?? 1
        let w = Int(ceil(bounds.width * scale))
        let h = Int(ceil(bounds.height * scale))
        guard let paint, w > 0, h > 0, w <= 8192, h <= 8192,
            let bitmap = CGContext(
                data: nil, width: w, height: h, bitsPerComponent: 8, bytesPerRow: 0,
                space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        else { return nil }
        bitmap.translateBy(x: 0, y: CGFloat(h))
        bitmap.scaleBy(x: scale, y: -scale)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: bitmap, flipped: true)
        paint(bounds, time, nil)
        NSGraphicsContext.restoreGraphicsState()
        return bitmap.makeImage()
    }
    func encodeFrame(to target: MTLTexture, time: Double) -> MTLCommandBuffer? {
        guard let paint, let renderer = Self.renderer, let buffer = renderer.queue.makeCommandBuffer() else {
            return nil
        }
        let pass = PanelPass(renderer, buffer: buffer, scale: window?.backingScaleFactor ?? 1)
        paint(bounds, time, pass)
        return pass.encode(to: target) ? buffer : nil
    }

    override func draw(_ dirtyRect: NSRect) {
        guard paint != nil else { return }
        let time = ProcessInfo.processInfo.systemUptime
        guard let drawable = currentDrawable else {
            if device == nil { paint?(bounds, time, nil) }
            return
        }
        let buffer: MTLCommandBuffer
        let native = encodeFrame(to: drawable.texture, time: time)
        if nativeRendering != (native != nil) {
            nativeRendering = native != nil
            if native == nil || ProcessInfo.processInfo.environment["MTL_DEBUG_LAYER"] == "1" {
                NSLog(
                    "MinusIME %@ rendering via %@", status ? "status" : "candidates",
                    native == nil ? "Core Graphics fallback" : "Metal")
            }
        }
        if let native {
            buffer = native
        } else {
            guard let fallback = Self.fallback, let command = Self.fallbackQueue?.makeCommandBuffer(),
                let image = renderFrame(time: time)
            else { return }
            buffer = command
            let frame = CIImage(cgImage: image)
            fallback.render(
                frame, to: drawable.texture, commandBuffer: buffer, bounds: frame.extent,
                colorSpace: CGColorSpace(name: CGColorSpace.sRGB)!)
        }
        buffer.present(drawable)
        buffer.commit()
        let pause = !(animated?() ?? false)
        if isPaused != pause {
            enableSetNeedsDisplay = pause
            isPaused = pause
        }
    }
}
private final class Popup: NSPanel {
    let surface = Surface()
    init(status: Bool = false) {
        super.init(
            contentRect: surface.bounds, styleMask: [.nonactivatingPanel, .borderless], backing: .buffered, defer: false
        )
        animationBehavior = .none
        contentView = surface
        surface.status = status
        isOpaque = false
        backgroundColor = .clear
        hasShadow = true
        level = .popUpMenu
        hidesOnDeactivate = false
        collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .transient, .ignoresCycle]
        if status && Engine.userDirectory == support { setFrameAutosaveName("MinusStatus") }
    }
    func present(_ rect: NSRect) {
        if frame != rect { setFrame(rect, display: false, animate: false) }
        surface.needsDisplay = true
        if !isVisible { orderFrontRegardless() }
    }
    func hide() {
        surface.isPaused = true
        surface.enableSetNeedsDisplay = true
        orderOut(nil)
    }
}

// Only change the displayed label. The engine keeps the original scalar for insertion.
func candidateDisplayText(_ text: String, font: NSFont) -> String {
    guard text.unicodeScalars.contains(where: { $0.value >= 0x20000 && $0.properties.isIdeographic }) else {
        return text
    }
    var result = ""
    for scalar in text.unicodeScalars {
        if scalar.value >= 0x20000 && scalar.properties.isIdeographic {
            let face = CTFontCreateForString(font, String(scalar) as CFString, CFRange(location: 0, length: 2))
            if CTFontCopyPostScriptName(face) as String == "LastResort" {
                result += "U+" + String(scalar.value, radix: 16, uppercase: true)
                continue
            }
        }
        result.unicodeScalars.append(scalar)
    }
    return result
}

final class Panels {
    private let status = Popup(status: true), candidate = Popup()
    private let logos = ["pinyin", "wubi"].map { name in
        Engine.dataDirectory.flatMap { data in
            NSImage(contentsOf: data.deletingLastPathComponent().appendingPathComponent(name + ".png"))
        } ?? NSImage(named: name)
    }
    func hide() {
        status.hide()
        candidate.hide()
    }
    func show(_ e: Engine, at rect: NSRect, controller: InputSession) {
        let skin = e.isolated ? Skin(folder: nil) : Skin.current
        let cursor = rect == .zero ? NSEvent.mouseLocation : rect.origin
        let screen =
            (NSScreen.screens.first { $0.frame.contains(cursor) } ?? NSScreen.main)?.visibleFrame
            ?? NSRect(x: 0, y: 0, width: 1024, height: 768)
        let state = e.state
        if e.isolated {
            status.hide()
        } else {
            let modes = [state.chinese, state.fullWidth, state.punctuation, false]
            let layout = StatusLayout(skin)
            let buttons = layout.buttons
            let w = layout.size.width
            let h = layout.size.height
            let logo = logos[e.wubi ? 1 : 0]
            let bar = status.surface
            bar.animated = { skin.animated("status") }
            bar.paint = { [weak bar] bounds, t, pass in
                skin.background("status", bounds, t, pass: pass)
                if !layout.logo.isEmpty, let logo {
                    if let pass {
                        pass.image(logo, in: layout.logo)
                    } else {
                        logo.draw(
                            in: layout.logo, from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true,
                            hints: nil)
                    }
                }
                for (i, box) in buttons.enumerated() {
                    let over = bar?.hover.map { box.contains($0) } ?? false
                    let frame = over ? (bar?.pressed == true ? 2 : 1) : 0
                    let key = "icon-\(i)-\(modes[i] ? 1 : 0)-"
                    if let icon = skin.image(key + String(frame), section: "status", time: t)
                        ?? skin.image(key + "0", section: "status", time: t)
                    {
                        if let pass {
                            pass.image(icon, in: box)
                            continue
                        }
                        icon.draw(
                            in: box, from: .zero, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
                    } else if let strip = skin.image(key + "strip", section: "status", time: t) {
                        let width = strip.size.width / 4
                        let src = NSRect(x: width * CGFloat(frame), y: 0, width: width, height: strip.size.height)
                        if let pass {
                            pass.image(strip, in: box, source: src)
                            continue
                        }
                        strip.draw(
                            in: box, from: src, operation: .sourceOver, fraction: 1, respectFlipped: true, hints: nil)
                    } else if let pass {
                        pass.button(i, modes[i], box, hot: over, pressed: frame == 2)
                    } else {
                        drawStatusButton(i, modes[i], box, hot: over, pressed: frame == 2)
                    }
                }
            }
            bar.hit = { [weak controller] p in
                guard let i = buttons.firstIndex(where: { $0.contains(p) }) else { return }
                if i == 3 {
                    controller?.openResources(dict: false)
                } else {
                    controller?.action([MinusLanguage, MinusWidth, MinusPunctuation][i])
                }
            }
            var position = status.frame.origin
            if status.frame.width <= 1 || !NSScreen.screens.contains(where: { $0.visibleFrame.contains(position) }) {
                position = NSPoint(x: screen.maxX - w - 24, y: screen.minY + 24)
            }
            if let desktop = NSScreen.screens.first(where: { $0.visibleFrame.contains(position) })?.visibleFrame {
                position.x = max(desktop.minX, min(desktop.maxX - w, position.x))
                position.y = max(desktop.minY, min(desktop.maxY - h, position.y))
            }
            status.alphaValue = max(0.01, min(1, skin.values("status", "opacity", [255])[0] / 255))
            status.present(NSRect(origin: position, size: NSSize(width: w, height: h)))
        }
        guard !e.marked.isEmpty, rect != .zero || (!e.isolated && e.option("followCaret") == 0) else {
            candidate.hide()
            return
        }
        let section = e.horizontal ? "horizontal" : "vertical"
        let duckling = skin.sections["skin"]?["source"] == "skn"
        candidate.hasShadow = !duckling
        if duckling {
            let backing = NSScreen.screens.first { $0.frame.contains(cursor) }?.backingScaleFactor ?? 2
            let layout = DucklingCandidates(e, skin: skin, screen: screen.size, backing: backing)
            let surface = candidate.surface
            surface.section = section
            surface.animated = nil
            surface.paint = { [weak surface] _, _, pass in layout.draw(hover: surface?.hover, pass: pass) }
            surface.hit = { [weak controller] p in layout.click(p, controller: controller) }
            present(e, controller, rect, screen, layout.size.width, layout.size.height)
            return
        }
        let artwork = skin.image(section, section: section, time: 0)?.size ?? .zero
        let split =
            !e.horizontal
            && skin.image("composition", section: "composition", time: 0) != nil
        var pad = skin.values(section, "margin", [10, 8, 10, 8]).map { max(4, min(320, $0)) }
        if skin.sections["skin"]?["source"] == "qpys" {
            for index in 0..<16 {
                let spec = skin.values(section, "overlay" + String(index), [0, 0, 0, 0, 0])
                if spec[0] >= 6 { pad[2] = max(pad[2], min(300, spec[3] + spec[1] + 4)) }
            }
        }
        let source = skin.sections["skin"]?["source"]
        let scale: CGFloat = e.wubi ? [0.8, 1, 1.25][e.option("fontSize")] : 1
        let fonts = [false, true].flatMap { code in
            [false, true].map { latin in
                skin.font(section, code: code, size: skin.folder == nil && !code ? 17 : 15, latin: latin, scale: scale)
            }
        }
        let spacing = skin.values(section, "candidate_space", source == "bps" ? [-1, 4] : [6, 3])
        let spaceX =
            spacing[0] < 0 ? min(30, floor((fonts[0].ascender - fonts[0].descender) * 0.7)) : min(60, spacing[0])
        let spaceY = min(60, max(0, spacing[1]))
        let title = String(cString: minusTitle(e.ptr))
        let gap = skin.values(section, "candidate_gap", [spaceY])[0]
        let codePadding = skin.values(split ? "composition" : section, split ? "margin" : "code_margin", pad).map {
            max(4, min(320, $0))
        }
        let limit = max(180, min(820, screen.width - 32) - pad[2])
        var header: CGFloat = 0
        var x = codePadding[0]
        var y = codePadding[1]
        if e.wubi && e.option("layout") == 0 && source == "bps" && skin.sections[section]?["code_margin"] != nil {
            y += (fonts[0].ascender - fonts[0].descender + max(0, gap)) / 2
        }
        var right = x
        var bottom = y
        let padding: CGFloat = skin.folder == nil ? 3 : 1
        let baseline = ceil(fonts.map { $0.ascender + max(0, $0.leading) }.max()!) + padding
        let lineHeight = baseline + ceil(fonts.map { -$0.descender }.max()!) + padding
        var items = [(Int, CTLine, NSRect)]()
        let ellipsis = CTLineCreateWithAttributedString(
            NSAttributedString(string: "…", attributes: [.font: fonts[0], .foregroundColor: NSColor.labelColor]))
        for (index, text, prediction) in [(-1, title, false)] + e.rows() {
            let code = index < 0
            let selected = index == state.selected
            let font = fonts[code ? 2 : 0]
            let color = skin.color(
                section, code ? "code" : selected ? "selected" : "text",
                code ? .secondaryLabelColor : selected ? .white : prediction ? .systemBlue : .labelColor)
            let marker = selected && e.option("hideMarker") == 0 ? "▸ " : ""
            let label = NSMutableAttributedString(
                string: marker + candidateDisplayText(text, font: font),
                attributes: [.font: font, .foregroundColor: color])
            let latin = fonts[code ? 3 : 1]
            if latin != font {
                for (offset, unit) in label.string.utf16.enumerated() where unit < 128 {
                    label.addAttribute(.font, value: latin, range: NSRange(location: offset, length: 1))
                }
            }
            let line = CTLineCreateWithAttributedString(label)
            let width = max(
                14, min(limit - pad[0], ceil(CGFloat(CTLineGetTypographicBounds(line, nil, nil, nil))) + 12))
            let height = lineHeight
            if !code && (items.count == 1 || x > pad[0])
                && (x + width > limit || !e.horizontal || (items.count == 1 && !(e.wubi && e.option("layout") == 0)))
            {
                x = pad[0]
                y =
                    split && items.count == 1
                    ? header + pad[1] : bottom + (items.count == 1 ? min(100, max(0, gap)) : spaceY)
            }
            let box = NSRect(x: x, y: y, width: width, height: height)
            if split && code { header = box.maxY + codePadding[3] }
            let visible = CTLineCreateTruncatedLine(line, Double(box.width - 10), .end, ellipsis) ?? line
            items.append((index, visible, box))
            bottom = max(bottom, box.maxY)
            right = max(right, box.maxX)
            x = box.maxX + spaceX
        }
        let width = min(screen.width, max(100, artwork.width, ceil(right + pad[2])))
        let height = min(screen.height, max(header + artwork.height, ceil(bottom + pad[3])))
        let headerHeight = header
        candidate.surface.section = section
        candidate.surface.animated = { skin.animated(section) || (split && skin.animated("composition")) }
        candidate.surface.paint = { bounds, t, pass in
            if headerHeight > 0 {
                skin.background(
                    "composition", NSRect(x: 0, y: 0, width: bounds.width, height: headerHeight), t, pass: pass)
                if let pass {
                    pass.translateY(headerHeight)
                } else {
                    NSGraphicsContext.saveGraphicsState()
                    NSGraphicsContext.current?.cgContext.translateBy(x: 0, y: headerHeight)
                }
                skin.background(
                    section, NSRect(x: 0, y: 0, width: bounds.width, height: bounds.height - headerHeight), t,
                    pass: pass)
                if let pass { pass.translateY(-headerHeight) } else { NSGraphicsContext.restoreGraphicsState() }
            } else {
                skin.background(section, bounds, t, pass: pass)
            }
            for (index, line, box) in items {
                if index == state.selected {
                    let color = NSColor.selectedContentBackgroundColor.withAlphaComponent(skin.folder == nil ? 1 : 0.2)
                    if let pass {
                        pass.fill(box, color, radius: 5)
                    } else {
                        color.setFill()
                        NSBezierPath(roundedRect: box, xRadius: 5, yRadius: 5).fill()
                    }
                }
                if let pass {
                    pass.text(line, at: CGPoint(x: box.minX + 6, y: box.minY + baseline), clip: box)
                } else if let context = NSGraphicsContext.current?.cgContext {
                    context.saveGState()
                    context.clip(to: box)
                    context.translateBy(x: box.minX + 6, y: box.minY + baseline)
                    context.scaleBy(x: 1, y: -1)
                    context.textMatrix = .identity
                    context.textPosition = .zero
                    CTLineDraw(line, context)
                    context.restoreGState()
                }
            }
        }
        candidate.surface.hit = { [weak controller] p in
            if let row = items.first(where: { $0.0 >= 0 && $0.2.contains(p) }) { controller?.choose(row.0) }
        }
        present(e, controller, rect, screen, width, height)
    }

    private func present(
        _ e: Engine, _ controller: InputSession, _ rect: NSRect, _ screen: NSRect, _ width: CGFloat, _ height: CGFloat
    ) {
        let follow = e.isolated || e.option("followCaret") == 1
        let left = follow ? rect.minX : screen.midX - width / 2
        var low = follow ? rect.minY - height - 4 : screen.minY + 72
        if low < screen.minY { low = rect.maxY + 4 }
        let base: NSWindow.Level = !e.isolated && e.option("topmost") == 1 ? .popUpMenu : .floating
        candidate.level = NSWindow.Level(rawValue: max(base.rawValue, (controller.target?.level ?? 0) + 1))
        candidate.present(
            NSRect(
                x: max(screen.minX, min(screen.maxX - width, left)),
                y: max(screen.minY, min(screen.maxY - height, low)), width: width, height: height))
    }
}

extension Skin {
    static let changed = Notification.Name("MinusIME.SkinChanged")
    static func refresh() {
        let name = imeDefaults.string(forKey: "skin")
        guard current.folder?.lastPathComponent != name else { return }
        let folder = name.flatMap { UUID(uuidString: $0) }.map {
            support.appendingPathComponent("skins").appendingPathComponent($0.uuidString)
        }
        current = Skin(folder: folder)
        NotificationCenter.default.post(name: changed, object: nil)
    }
    static func installed(_ root: URL) -> [Skin] {
        let folders =
            (try? FileManager.default.contentsOfDirectory(
                at: root.appendingPathComponent("skins"), includingPropertiesForKeys: nil)) ?? []
        return folders.map { Skin(folder: $0) }.filter { $0.sections["skin"]?["version"] == "2" }.sorted {
            $0.name < $1.name
        }
    }
    static func activate(_ skin: Skin, persist: Bool = true) {
        current = skin
        if persist { imeDefaults.set(skin.folder?.lastPathComponent, forKey: "skin") }
        NotificationCenter.default.post(name: changed, object: nil)
        InputSession.active?.display()
    }
    static func install(_ url: URL, root: URL, completion: @escaping (String?) -> Void) {
        let folder = root.appendingPathComponent("skins").appendingPathComponent(UUID().uuidString)
        DispatchQueue.global(qos: .userInitiated).async {
            let ok: Bool
            do {
                try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
                ok = minusSkin(url.path, folder.path)
            } catch { ok = false }
            DispatchQueue.main.async {
                let skin = Skin(folder: folder)
                guard ok,
                    ["vertical", "horizontal", "status"].contains(where: { skin.image($0, section: $0, time: 0) != nil }
                    )
                else {
                    try? FileManager.default.removeItem(at: folder)
                    completion("无法导入皮肤，请检查文件格式和图像。")
                    return
                }
                activate(skin, persist: root == support)
                completion(nil)
            }
        }
    }
    func preview() -> NSImage {
        let size = NSSize(width: 520, height: 192)
        return NSImage(size: size, flipped: true) { rect in
            if self.sections["skin"]?["source"] == "skn" {
                let rows = ["nihao", "你好", "您好"].enumerated().map { index, word in
                    DucklingCandidates.Row(
                        index: index - 1, sequence: index == 0 ? "" : "\(index).", word: word, hint: "")
                }
                let state = MinusState(
                    chinese: true, fullWidth: false, punctuation: true, beep: 0, selected: 0, page: 1, pages: 2)
                let layout = DucklingCandidates(
                    skin: self, rows: rows, state: state, horizontal: false, single: false, screen: rect.size,
                    backing: 2)
                layout.draw()
                self.image("status", section: "status", time: 0)?.draw(
                    at: NSPoint(x: 0, y: 142), from: .zero, operation: .sourceOver, fraction: 1)
                return true
            }
            let horizontal = self.image("horizontal", section: "horizontal", time: 0) != nil || self.folder == nil
            let section = horizontal ? "horizontal" : "vertical"
            let frame = NSRect(x: 0, y: 0, width: rect.width, height: 132)
            self.background(section, frame, 0)
            let pad = self.values(section, "margin", [18, 12, 18, 12])
            let x = min(130, max(8, pad[0]))
            let y = min(32, max(8, pad[1]))
            for (i, text) in ["nihao", "1. 你好", "2. 您好"].enumerated() {
                let font = self.font(section, code: i == 0, size: 17)
                let color = self.color(section, ["code", "selected", "text"][i], i == 1 ? .systemBlue : .labelColor)
                (text as NSString).draw(
                    at: NSPoint(
                        x: x + (horizontal && i == 2 ? 120 : 0), y: y + CGFloat(horizontal ? min(1, i) : i) * 32),
                    withAttributes: [.font: font, .foregroundColor: color])
            }
            if let status = self.image("status", section: "status", time: 0) {
                let scale = min(1, rect.width / status.size.width, 48 / status.size.height)
                status.draw(
                    in: NSRect(x: 0, y: 142, width: status.size.width * scale, height: status.size.height * scale))
            }
            return true
        }
    }
}
