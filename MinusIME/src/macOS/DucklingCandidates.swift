import AppKit
import CoreText

// SKN coordinates are bitmap pixels. Lay out at the artwork's native resolution,
// then convert to AppKit points once for both drawing and hit testing.
struct DucklingCandidates {
    struct Row {
        let index: Int
        let sequence, word, hint: String
    }
    private let skin: Skin
    private let section: String
    private let state: MinusState
    private let unit: CGFloat
    private let baseline: CGFloat
    private let frame: NSRect
    private let fill: NSRect
    private let separator: NSRect
    private let caret: NSRect
    private let buttons: [NSRect]
    private let lines: [(Int, CTLine, NSRect)]
    let size: NSSize

    init(_ engine: Engine, skin: Skin, screen: NSSize, backing: CGFloat) {
        let rows = (-1..<9).compactMap { index -> Row? in
            let parts = minusParts(engine.ptr, Int32(index))
            guard let word = parts.word else { return nil }
            return Row(
                index: index, sequence: String(cString: parts.sequence), word: String(cString: word),
                hint: String(cString: parts.hint))
        }
        self.init(
            skin: skin, rows: rows, state: engine.state, horizontal: engine.horizontal,
            single: engine.wubi && engine.option("layout") == 0, screen: screen, backing: backing,
            fontScale: engine.wubi ? [0.8, 1, 1.25][engine.option("fontSize")] : 1)
    }

    init(
        skin: Skin, rows: [Row], state: MinusState, horizontal: Bool, single: Bool, screen: NSSize,
        backing: CGFloat, fontScale: CGFloat = 1
    ) {
        self.skin = skin
        self.state = state
        let section = horizontal ? "horizontal" : "vertical"
        self.section = section
        let unit = 1 / min(2, max(1, backing))
        self.unit = unit
        let em = (16 * fontScale / unit).rounded()
        let height = em + 1
        baseline = (em * 0.85).rounded()
        let font =
            NSFont(name: "SimSong-Regular", size: em) ?? NSFont(name: "STSong", size: em)
            ?? NSFont.systemFont(ofSize: em)
        let text = skin.color(section, "text", .black)
        let selected = skin.color(section, "selected", .systemRed)
        let code = skin.color(section, "code", .systemBlue)
        let number = skin.color(section, "sequence", text)
        let prompt = skin.color(section, "prompt", code)
        let shadow = skin.values(section, "shadow", [0, 0, 0, 0]).map { min(64, max(0, $0)) }
        let pad = skin.values(section, "margin", [12, 8, 12, 8]).map { min(160, max(0, $0)) }
        let left = pad[0] + shadow[0]
        let top = pad[1] + shadow[1]
        let right = pad[2] + shadow[2]
        let bottom = pad[3] + shadow[3]
        let limit = max(40, min(screen.width - 16, 840) / unit - left - right)
        let strip = skin.image("buttons", section: section, time: 0)
        let side = min(64, strip?.size.height ?? 0)
        let toolbar = 4 * side
        let gap = max(6, (em * 0.375).rounded())
        let artwork = skin.image(section, section: section, time: 0)?.size ?? .zero
        var items: [(Int, CTLine, NSRect)] = []
        var x = left
        var y = top
        var extent = left
        var cursor = NSRect.zero
        for row in rows {
            let title = row.index < 0
            let color = title ? code : row.index == state.selected ? selected : text
            // Leave a small bearing between the word and its prompt. The caret
            // and the separator retain their own positions in bitmap pixels.
            let bearing = row.hint.isEmpty ? 0 : max(1, (em / 16).rounded())
            let label = NSMutableAttributedString()
            for (value, ink) in [
                (row.sequence, number), (candidateDisplayText(row.word, font: font), color), (row.hint, prompt),
            ] {
                label.append(NSAttributedString(string: value, attributes: [.font: font, .foregroundColor: ink]))
            }
            let wordEnd = label.length - row.hint.utf16.count
            if bearing > 0 && wordEnd > 0 {
                label.addAttribute(.kern, value: bearing, range: NSRange(location: wordEnd - 1, length: 1))
            }
            let line = CTLineCreateWithAttributedString(label)
            let reserve = title ? (single ? 2 : toolbar + gap) : 0
            let width = max(1, min(limit - reserve, ceil(CGFloat(CTLineGetTypographicBounds(line, nil, nil, nil)))))
            if !title && x > left && (!horizontal || (items.count == 1 && !single) || x + width > left + limit) {
                y += height + (items.count == 1 && !single ? gap : 0)
                x = left
            }
            let box = NSRect(x: x, y: y, width: width, height: height)
            let visible = CTLineCreateTruncatedLine(line, Double(box.width), .end, nil) ?? line
            items.append((row.index, visible, box))
            if title { cursor = NSRect(x: box.maxX + 1, y: top, width: 1, height: height) }
            extent = max(extent, box.maxX + reserve)
            x = box.maxX + (title ? gap * 2 : gap)
        }
        let minWidth = horizontal ? artwork.width : max(artwork.width, left + 9 * em + 2 + right)
        let width = min(screen.width / unit, max(minWidth, extent + right)).rounded(.up)
        let total = min(screen.height / unit, max(artwork.height, y + height + bottom + 4)).rounded(.up)
        size = NSSize(width: ceil(width * unit), height: ceil(total * unit))
        let w = width
        let h = total
        frame = NSRect(x: 0, y: 0, width: w, height: h)
        let inset = skin.values(section, "fill_insets", [0, 0, 0, 0]).map { max(0, $0) }
        fill = NSRect(
            x: inset[0], y: inset[1], width: max(0, w - inset[0] - inset[2]), height: max(0, h - inset[1] - inset[3]))
        lines = items
        caret = cursor
        separator =
            single
            ? NSRect(x: cursor.maxX + gap - 1, y: top, width: 1, height: height)
            : NSRect(
                x: floor(left / 2), y: top + height + floor(gap / 2) - 1, width: max(0, w - right - floor(left / 2)),
                height: 1)
        buttons =
            single || side == 0
            ? []
            : (0..<4).map { index in
                NSRect(
                    x: w - right - CGFloat(4 - index) * side, y: top + floor((height - side) / 2), width: side,
                    height: side)
            }
    }

    func draw(hover: NSPoint? = nil, pass: PanelPass? = nil) {
        let context = pass == nil ? NSGraphicsContext.current?.cgContext : nil
        context?.saveGState()
        defer { context?.restoreGState() }
        context?.scaleBy(x: unit, y: unit)
        context?.interpolationQuality = .none
        context?.setShouldSmoothFonts(false)
        pass?.useBitmapUnits(unit)
        skin.background(section, frame, 0, pass: pass)
        func draw(_ image: NSImage, in box: NSRect, source: NSRect? = nil, copy: Bool = false) {
            if let pass {
                pass.image(image, in: box, source: source, copy: copy)
            } else {
                image.draw(
                    in: box, from: source ?? .zero, operation: copy ? .copy : .sourceOver,
                    fraction: 1, respectFlipped: true, hints: nil)
            }
        }
        func image(_ name: String) -> NSImage? { skin.image(name, section: section, time: 0) }
        if section == "vertical", !fill.isEmpty, let gradient = image("candidate-fill") {
            // Replace the center so the frame and gradient don't compound their opacity.
            draw(gradient, in: fill, copy: true)
        }
        if let divider = image(separator.width == 1 ? "separator-v" : "separator-h") {
            draw(divider, in: separator)
        }
        let frames = [
            state.fullWidth ? 0 : 1, state.punctuation ? 2 : 3, state.page > 1 ? 4 : 5,
            state.page < state.pages ? 6 : 7,
        ]
        for (i, box) in buttons.enumerated() {
            let hot = hover.map { box.contains(point($0)) && enabled(i) } ?? false
            guard let strip = (hot ? image("buttons-hot") : nil) ?? image("buttons") else { continue }
            let width = strip.size.width / 8
            let source = NSRect(x: CGFloat(frames[i]) * width, y: 0, width: width, height: strip.size.height)
            draw(strip, in: box, source: source)
        }
        let color = skin.color(section, "caret", .black)
        if let pass {
            pass.fill(caret, color)
        } else {
            color.setFill()
            caret.fill()
        }
        for (index, line, box) in lines {
            let offset: CGFloat = index < 0 ? 1 : 0
            let clip = box.offsetBy(dx: offset, dy: 0)
            let point = CGPoint(x: clip.minX, y: clip.minY + baseline + offset)
            if let pass {
                pass.text(line, at: point, clip: clip)
                continue
            }
            guard let context else { return }
            context.saveGState()
            context.clip(to: clip)
            context.translateBy(x: point.x, y: point.y)
            context.scaleBy(x: 1, y: -1)
            context.textMatrix = .identity
            context.textPosition = .zero
            CTLineDraw(line, context)
            context.restoreGState()
        }
    }
    private func point(_ p: NSPoint) -> NSPoint { NSPoint(x: p.x / unit, y: p.y / unit) }
    private func enabled(_ i: Int) -> Bool {
        (i != 2 || state.page > 1) && (i != 3 || state.page < state.pages)
    }
    func click(_ p: NSPoint, controller: InputSession?) {
        let location = point(p)
        if let index = buttons.firstIndex(where: { $0.contains(location) }), enabled(index) {
            controller?.action([MinusWidth, MinusPunctuation, MinusPrevious, MinusNext][index])
        } else if let item = lines.first(where: { $0.0 >= 0 && $0.2.contains(location) }) {
            controller?.choose(item.0)
        }
    }
}
