import AppKit
import zlib

// Two stored entries with a 3x3 bottom-up BGRA bitmap. Test transparency without relying on external skins.
func ducklingFixture(_ root: URL) throws -> String {
    func le(_ n: Int, _ bytes: Int = 4) -> [UInt8] {
        (0..<bytes).map { UInt8(truncatingIfNeeded: n >> ($0 * 8)) }
    }
    let key: [UInt8] = [0x0f, 0x5c, 0x2d, 0x9e, 0x94, 0x4e, 0x14, 0x7b, 0x13, 0x4e, 0x28, 0x75, 0x87, 0x65, 0x63, 0x68]
    func stored(_ data: [UInt8]) -> [UInt8] {
        data.enumerated().map { $0.element ^ key[$0.offset % key.count] }
    }
    var pixels: [UInt8] = [66, 77]
    for n in [90, 0, 54, 40, 3, 3, 0x200001, 0, 36, 0, 0, 0, 0] { pixels += le(n) }
    for i in 0..<9 { pixels += le(i == 0 ? 0 : 0xeca0_b0c0) }
    let ini =
        "[SkinInfo]\nname=Test\n[CandWindow_H1]\npvr_img_file=test.bmp\npvr_bdr_size=1,1,1,1\n[StatusBar]\nimg0=test.bmp\n"
    var body = [UInt8]()
    var directory = [UInt8]()
    for (name, data) in [("skin.ini", Array(ini.utf8)), ("test.bmp", pixels)] {
        precondition(data.count < 260)
        let offset = body.count
        body += le(0x0403_435a) + stored(data)
        directory += le(0x0201_435a) + [UInt8](repeating: 0, count: 12)
        directory += le(Int(crc32(0, data, UInt32(data.count))))
        directory += le(data.count) + le(data.count) + le(name.utf8.count, 2)
        directory += [UInt8](repeating: 0, count: 12)
        directory += le(offset) + stored(Array(name.utf8))
    }
    let url = root.appendingPathComponent("fixture.skn")
    var footer = le(0x0605_435a) + le(0) + le(2, 2) + le(2, 2)
    footer += le(directory.count) + le(body.count) + le(0, 2)
    var file = Data(body + directory + footer)
    try file.write(to: url)
    let bad = root.appendingPathComponent("bad.skn")
    file[4] ^= 1
    try file.write(to: bad)
    precondition(!minusSkin(bad.path, root.path))
    return url.path
}

// The vendor A/B series is also checked by checkDuckling in the Windows test.
func checkDuckling(_ skin: Skin, folder: URL, stem: String) throws {
    precondition(skin.sections["skin"]?["source"] == "skn")
    var assets = ["horizontal", "vertical", "status"]
    if FileManager.default.fileExists(atPath: folder.appendingPathComponent("candidate-fill.bgra").path) {
        assets.append("candidate-fill")
    }
    for name in assets {
        guard let image = skin.image(name, section: name, time: 0) else { throw CocoaError(.fileReadCorruptFile) }
        let pixels = try Data(contentsOf: folder.appendingPathComponent(name + ".bgra"))
        precondition(pixels.count == Int(image.size.width * image.size.height) * 4)
        // Check the cached image against the original BGRA for every vendor skin.
        let bitmap = NSBitmapImageRep(cgImage: image.cgImage(forProposedRect: nil, context: nil, hints: nil)!)
        for y in 0..<bitmap.pixelsHigh {
            for x in 0..<bitmap.pixelsWide {
                let alpha = Int(pixels[(y * bitmap.pixelsWide + x) * 4 + 3])
                let actual = Int((bitmap.colorAt(x: x, y: y)!.alphaComponent * 255).rounded())
                precondition(actual == alpha, "Changed transparency in \(stem)/\(name) at \(x),\(y)")
            }
        }
        if name == "candidate-fill" { continue }
        if name == "status" {
            if stem == "Skin-A01" {
                precondition(stride(from: 3, to: pixels.count, by: 4).contains { pixels[$0] == 0 })
            }
            continue
        }
        for i in stride(from: 0, to: pixels.count, by: 4) where pixels[i + 3] != 0 {
            precondition(
                !(pixels[i] == 255 && pixels[i + 1] == 0 && pixels[i + 2] == 255), "visible magenta in " + stem)
        }
        if stem == "Skin-A02" || stem == "Skin-A03" {
            let i = 4 * (30 * 60 + 30)
            precondition(Array(pixels[i..<(i + 4)]) == [255, 255, 255, 236])
        }
        if stem == "Skin-B02" {
            precondition(pixels.prefix(4).allSatisfy { $0 == 0 } && pixels[(20 * 60 + 5) * 4 + 3] == 236)
        }
    }
    let layout = StatusLayout(skin)
    for (i, box) in layout.buttons.enumerated() {
        let center = NSPoint(x: box.midX, y: box.midY)
        precondition(layout.buttons.firstIndex(where: { $0.contains(center) }) == i)
        precondition(NSRect(origin: .zero, size: layout.size).contains(box))
    }
    if stem == "Skin-A01" {
        precondition(skin.values("vertical", "slice", [0, 0, 0, 0]) == [10, 10, 10, 10])
        precondition(skin.values("vertical", "margin", [0, 0, 0, 0]) == [12, 8, 12, 8])
        precondition(skin.sections["horizontal"]?["selected"] == "B42020")
        precondition(skin.sections["horizontal"]?["text"] == "000000")
        precondition(skin.sections["horizontal"]?["code"] == "0030D8")
        for (name, w, h) in [
            ("candidate-fill", 32, 220), ("buttons", 112, 14), ("buttons-hot", 112, 14), ("separator-h", 150, 1),
            ("separator-v", 1, 32),
        ] {
            precondition(skin.image(name, section: "vertical", time: 0)?.size == NSSize(width: w, height: h))
        }
        precondition(skin.sections["vertical"]?["sequence"] == "000000")
        precondition(skin.sections["vertical"]?["prompt"] == "0030D8")
        precondition(skin.sections["vertical"]?["caret"] == "2D3741")
        precondition(layout.size == NSSize(width: 89, height: 23))
        for (index, p) in [(63, 10), (30, 12), (46, 11), (12, 11)].enumerated() {
            precondition(layout.buttons[index].contains(NSPoint(x: p.0, y: p.1)))
        }
    }
}

// Exercise the real window separately from fixed sample text so dictionary
// updates cannot change the visual reference.
func checkDucklingPanel(_ input: InputSession, _ engine: Engine, _ skin: Skin) throws {
    let surface = NSApp.windows.compactMap { $0.contentView as? Surface }.first {
        !$0.status && $0.window?.isVisible == true
    }!
    precondition(engine.state.page == 1 && engine.state.pages > 1)
    let state = engine.state
    let unit = 1 / (surface.window?.backingScaleFactor ?? 2)
    func click(_ index: Int) {
        let x = surface.bounds.width - (17 + CGFloat(3 - index) * 14 + 7) * unit
        surface.hit?(NSPoint(x: x, y: 8 * unit + 8))
    }
    click(0)
    precondition(engine.state.fullWidth != state.fullWidth)
    click(0)
    click(1)
    precondition(engine.state.punctuation != state.punctuation)
    click(1)
    click(2)
    precondition(engine.state.page == 1)
    click(3)
    precondition(engine.state.page == 2)
    click(2)
    precondition(engine.state.page == 1)
    surface.hit?(NSPoint(x: 12, y: 8 * unit + 30))
    precondition(engine.marked.isEmpty)

    let rows = [("gg", ""), ("五", "hg"), ("王", "gg"), ("环", "iy"), ("珷", "ah"), ("璢", "al")].enumerated().map {
        i, item in
        DucklingCandidates.Row(index: i - 1, sequence: i == 0 ? "" : "\(i).", word: item.0, hint: item.1)
    }
    let layout = DucklingCandidates(
        skin: skin, rows: rows, state: state, horizontal: false, single: false,
        screen: NSSize(width: 1000, height: 768), backing: 2)
    precondition(layout.size == NSSize(width: 160, height: 118))
    let bitmap = NSBitmapImageRep(
        bitmapDataPlanes: nil, pixelsWide: 320, pixelsHigh: 236, bitsPerSample: 8,
        samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0
    )!
    let context = NSGraphicsContext(bitmapImageRep: bitmap)!.cgContext
    context.translateBy(x: 0, y: 236)
    context.scaleBy(x: 2, y: -2)
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: true)
    layout.draw()
    func pixel(_ x: Int, _ y: Int) -> [Int] {
        var p = [Int](repeating: 0, count: 4)
        bitmap.getPixel(&p, atX: x, y: y)
        return p
    }
    // Sample the premultiplied pixels before adding the white reference backdrop.
    // A dark editor should still see a pale blue top fading to white.
    let top = pixel(190, 10)
    let middle = pixel(190, 110)
    let bottom = pixel(190, 210)
    for sample in [top, middle, bottom] {
        precondition(sample[3] == 236)
    }
    precondition(top[0] >= 200 && top[2] >= top[0] + 10)
    precondition(top[0] + 13 < middle[0] && middle[0] + 8 < bottom[0])
    precondition(bottom.prefix(3).allSatisfy { $0 >= bottom[3] - 1 })
    context.setBlendMode(.destinationOver)
    context.setFillColor(NSColor.white.cgColor)
    context.fill(NSRect(origin: .zero, size: layout.size))
    NSGraphicsContext.restoreGraphicsState()
    // The vendor frame is 314 x 230 before its 5px shadow. Check the actual
    // raster without depending on font antialiasing or an installed font version.
    precondition(pixel(130, 0)[0] < 215 && pixel(130, 1)[0] > 250)
    precondition(pixel(5, 4)[0] < 245 && pixel(130, 200)[0] > 250)
    precondition(pixel(45, 10)[0] < 85 && pixel(130, 46)[0] + 25 < pixel(130, 45)[0])
    precondition(pixel(130, 229)[0] < 215 && pixel(130, 230)[0] < pixel(130, 231)[0])
    precondition(pixel(130, 231)[0] < pixel(130, 234)[0])
    for x in stride(from: 246, to: 302, by: 14) {
        precondition((x..<(x + 14)).contains { i in (16..<30).contains { pixel(i, $0)[0] < 140 } })
    }
    func hasInk(_ columns: Range<Int>, _ predicate: ([Int]) -> Bool) -> Bool {
        columns.contains { x in (53..<85).contains { predicate(pixel(x, $0)) } }
    }
    precondition(hasInk(12..<44) { $0[0] < 100 && $0[2] < 100 })
    precondition(hasInk(44..<76) { $0[0] > $0[1] + 70 })
    precondition(hasInk(76..<112) { $0[2] > $0[0] + 80 })
    precondition(pixel(39, 70)[0] > 225 && pixel(130, 70)[0] > 225)
    if let folder = ProcessInfo.processInfo.environment["MINUS_TEST_SNAPSHOT_DIR"] {
        let file = URL(fileURLWithPath: folder).appendingPathComponent("Skin-A01-reference.png")
        try bitmap.representation(using: .png, properties: [:])!.write(to: file)
    }
}
