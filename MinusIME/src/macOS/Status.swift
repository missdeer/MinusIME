import AppKit

struct StatusLayout {
    let size: NSSize
    let buttons: [NSRect]
    let logo: NSRect
    init(_ skin: Skin) {
        let art = skin.image("status", section: "status", time: 0)?.size ?? .zero
        let w = skin.values("status", "width", [art.width])[0]
        let h = skin.values("status", "height", [art.height])[0]
        guard w >= 4, h > 0 else {
            size = NSSize(width: 140, height: 29)
            buttons = (1...4).map { NSRect(x: $0 * 28, y: 0, width: 28, height: 29) }
            logo = NSRect(x: 6, y: 6, width: 16, height: 16)
            return
        }
        size = NSSize(width: w, height: h)
        let bounds = NSRect(origin: .zero, size: size)
        func slot(_ name: String) -> NSRect {
            let pos = skin.values("status", name, [0, 0, 0, 0])
            guard pos[2] > 0, pos[3] > 0 else { return .zero }
            return bounds.intersection(NSRect(x: pos[0], y: pos[1], width: pos[2], height: pos[3]))
        }
        var boxes = [NSRect]()
        var occupied = NSRect.null
        for key in ["language", "width", "punctuation", "skin"] {
            let box = slot("button_" + key)
            if box.isEmpty || boxes.contains(where: { $0.contains(NSPoint(x: box.midX, y: box.midY)) }) {
                boxes.append(.zero)
            } else {
                boxes.append(box)
                occupied = occupied.union(box)
            }
        }
        let count = boxes.filter { $0.isEmpty }.count
        if count > 0 {
            let side = min(24, h, floor(w / 4))
            let span = CGFloat(count) * side
            var x = occupied.maxX
            var y = max(0, min(h - side, occupied.midY - side / 2))
            let center = max(0, min(w - span, occupied.midX - span / 2))
            let qq = skin.sections["skin"]?["source"] == "qpys"
            if occupied.isEmpty {
                x = (w - span) / 2
                y = (h - side) / 2
            } else if (h >= 4 * side || qq) && occupied.maxY + side <= h {
                x = center
                y = h - side
            } else if qq && occupied.minY >= side {
                x = center
                y = 0
            } else if x + span > w && occupied.minX >= span {
                x = occupied.minX - span
            } else if x + span > w && (occupied.maxY + side <= h || occupied.minY >= side) {
                x = center
                y = occupied.maxY + side <= h ? h - side : 0
            } else if x + span > w {
                boxes = Array(repeating: .zero, count: 4)
                x = (w - side * 4) / 2
            }
            for index in boxes.indices where boxes[index].isEmpty {
                boxes[index] = NSRect(x: floor(x), y: floor(y), width: side, height: side)
                x += side
            }
        }
        buttons = boxes
        let legacy =
            skin.sections["skin"]?["source"] == "bps" && skin.sections["status"]?["logo"] == nil && h == 28
            && boxes[0] == NSRect(x: 27, y: 2, width: 26, height: 26)
        let space = legacy ? NSRect(x: 2, y: 1, width: 26, height: 26) : slot("logo")
        if !space.isEmpty {
            let side = min(16, space.width, space.height)
            let aligned = boxes[0].midY - side / 2
            let y = aligned >= space.minY && aligned + side <= space.maxY ? aligned : space.midY - side / 2
            let rect = NSRect(x: floor(space.midX - side / 2), y: floor(y), width: side, height: side)
            logo = boxes.contains(where: { $0.intersects(rect) }) ? .zero : rect
        } else {
            logo = .zero
        }
    }
}

// Use the same 16-unit symbols as the Win32 fallback, scaled inside each skin's actual slot.
func drawStatusButton(_ index: Int, _ on: Bool, _ box: NSRect, hot: Bool, pressed: Bool) {
    guard let context = NSGraphicsContext.current?.cgContext else { return }
    context.saveGState()
    defer { context.restoreGState() }
    context.clip(to: box)
    if hot {
        NSColor.selectedContentBackgroundColor.withAlphaComponent(pressed ? 0.4 : 0.2).setFill()
        NSBezierPath(roundedRect: box, xRadius: 3, yRadius: 3).fill()
    }
    let side = min(16, box.width, box.height)
    context.translateBy(x: box.midX - side / 2, y: box.midY - side / 2)
    context.scaleBy(x: side / 16, y: side / 16)
    let blue = NSColor(srgbRed: 0, green: 113 / 255, blue: 196 / 255, alpha: 1)
    blue.setFill()
    blue.setStroke()
    context.setLineWidth(1.4)
    switch index {
    case 0:
        let label = NSAttributedString(
            string: on ? "中" : "英",
            attributes: [.foregroundColor: blue, .font: NSFont.systemFont(ofSize: 15, weight: .semibold)])
        label.draw(at: NSPoint(x: 8 - label.size().width / 2, y: 8 - label.size().height / 2))
    case 1:
        if on {
            context.fillEllipse(in: NSRect(x: 2, y: 2, width: 12, height: 12))
        } else {
            context.move(to: CGPoint(x: 11.5, y: 1.5))
            context.addCurve(
                to: CGPoint(x: 2, y: 12), control1: CGPoint(x: 18.5, y: 8.5), control2: CGPoint(x: 9.5, y: 19))
            context.addCurve(
                to: CGPoint(x: 11.5, y: 1.5), control1: CGPoint(x: 8, y: 12), control2: CGPoint(x: 11, y: 8.5))
            context.fillPath()
        }
    case 2:
        let dot = NSRect(x: 2, y: 4, width: 3, height: 3)
        if on { context.strokeEllipse(in: dot) } else { context.fillEllipse(in: dot) }
        context.fillEllipse(in: NSRect(x: 9, y: 6, width: 4, height: 4))
        context.move(to: CGPoint(x: 12, y: 8))
        context.addCurve(
            to: CGPoint(x: 10, y: 13), control1: CGPoint(x: 12.5, y: 10), control2: CGPoint(x: 11.5, y: 12))
        context.strokePath()
    default:
        context.addLines(
            between: [(5, 2), (8, 4), (11, 2), (15, 6), (12, 9), (12, 14), (4, 14), (4, 9), (1, 6)].map {
                CGPoint(x: $0.0, y: $0.1)
            })
        context.fillPath()
    }
}
