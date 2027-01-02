import InputMethodKit
import Metal

let app = NSApplication.shared
Engine.dataDirectory = URL(fileURLWithPath: CommandLine.arguments[1])
try selfTest()
func selfTest() throws {
    let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
    defer { try? FileManager.default.removeItem(at: root) }
    Engine.userDirectory = root
    Skin.current = Skin(folder: nil)
    for wubi in [false, true] {
        let e = Engine(wubi, root: root)!
        for c in (wubi ? "wqvb" : "nihao").utf8 { precondition(e.send(Int(c) - 32, ascii: c)) }
        precondition(e.rows().first?.1.contains("你好") == true)
        precondition(e.send(32, ascii: 32) && e.committed == "你好")
        precondition(e.send(46, ascii: 46) && e.committed == "。")
        precondition(e.options.allSatisfy { e.option($0.key) >= 0 })
    }
    precondition(NSClassFromString("MinusInputController") != nil)
    if CommandLine.arguments.count == 2 {
        let oldClient = TestClient()
        do {
            let abandoned = InputSession(target: oldClient)
            precondition(abandoned.handle(event("x")))
            precondition(oldClient.marked == "x")
        }
        let client = TestClient()
        let controller = InputSession(target: client)
        controller.activate()
        precondition(controller.engine!.marked.isEmpty)
        for wubi in [false, true] {
            controller.change(wubi)
            for c in wubi ? "wqvb" : "nihao" {
                precondition(controller.handle(event(String(c))))
            }
            precondition(client.marked == (wubi ? "wqvb" : "nihao"))
            try renderPanels(wubi ? "wubi" : "pinyin")
            precondition(controller.handle(event(" ", code: 49)))
            precondition(client.text == "你好")
            client.text = ""
            precondition(controller.handle(event("a")))
            precondition(controller.handle(event("", code: 53)))
            precondition(client.marked.isEmpty && client.text.isEmpty)
        }
        for c in "wqvb" { precondition(controller.handle(event(String(c)))) }
        let rare = controller.engine!.rows().first { $0.1.contains("𠛈") }!
        let display = candidateDisplayText(rare.1, font: NSFont.systemFont(ofSize: 17))
        precondition(display.contains("𠛈") || display.contains("U+206C8"))
        controller.choose(rare.0)
        precondition(client.text == "𠛈" && client.marked.isEmpty)
        client.text = ""
        minusOption(controller.engine!.ptr, "quickEnglish", 1)
        for c in ";Hi" { precondition(controller.handle(event(String(c)))) }
        precondition(String(cString: minusTitle(controller.engine!.ptr)) == "英文  Hi")
        precondition(controller.handle(event("", code: 36)) && client.text == "Hi")
        client.text = ""
        controller.change(false)
        let p = controller.engine!.ptr
        minusOption(p, "chineseNumbers", 1)
        for digit in "123" { precondition(controller.handle(event(String(digit)))) }
        precondition(controller.handle(event("", code: 125)))
        precondition(controller.handle(event(" ", code: 49)) && client.text == "一百二十三")
        precondition(controller.action(MinusWidth))
        precondition(controller.handle(event(" ", code: 49)) && client.text.hasSuffix("　"))
        precondition(controller.action(MinusWidth))
        precondition(controller.handle(event("n")))
        precondition(controller.handle(event("i")))
        precondition(controller.engine!.state.pages > 1)
        precondition(controller.handle(event("", code: 121)) && controller.engine!.state.page == 2)
        precondition(controller.handle(event("", code: 116)) && controller.engine!.state.page == 1)
        precondition(controller.handle(event("", code: 53)))
        for i: Int32 in [1, 0] {
            let engine = controller.engine!
            precondition(controller.handle(event("n")))
            var completed = false
            engine.update(MinusSelectBase, index: i) { error in
                precondition(error == nil)
                completed = true
            }
            let deadline = Date().addingTimeInterval(20)
            while !completed && Date() < deadline { RunLoop.current.run(until: Date().addingTimeInterval(0.01)) }
            precondition(completed && minusSource(p) == i && client.marked.isEmpty)
        }
        verifyInputIcons()
        try verifyInputMenu(controller, client)
        verifyCaret(controller, client)
        try verifyParity(controller, client, root)
        precondition(minusLink("https://pinyin.sogou.com/d/dict/download_cell.php?id=42", true, 1) != nil)
        precondition(minusLink("https://example.org/unsafe.ssf", false, 1) == nil)
        let skinURL = "https://pinyin.sogou.com/d/skins/download.php?skin_id=23"
        precondition(String(cString: minusSkinPage(skinURL, "夜色")) == "「夜色」")
        precondition(String(cString: minusSkinPage(skinURL, "bad\nname")) == "sogou-23.ssf")
        precondition(minusSkinPage("https://example.org/", nil) == nil)
        controller.deactivate()
        verifyTextViewTracking()
    }
    let client = TestClient()
    let input = InputSession(target: client)
    var fixtures = Array(CommandLine.arguments.dropFirst(2))
    if fixtures.contains(where: { $0.hasSuffix("status-logo.bps") }) { fixtures.append(try ducklingFixture(root)) }
    for (index, name) in fixtures.enumerated() {
        // Use the same asynchronous import and activation as the local file chooser.
        let file = URL(fileURLWithPath: name)
        let previous = Skin.current
        var installed = false
        Skin.install(file, root: root) { error in
            precondition(error == nil, "Failed to import \(file.lastPathComponent)")
            installed = true
        }
        let deadline = Date().addingTimeInterval(20)
        while !installed && Date() < deadline { RunLoop.current.run(until: Date().addingTimeInterval(0.01)) }
        let skin = Skin.current
        precondition(installed && skin !== previous)
        let folder = skin.folder!
        if name == root.appendingPathComponent("fixture.skn").path {
            let bgra = try Data(contentsOf: folder.appendingPathComponent("vertical.bgra"))
            precondition(bgra.count == 36 && bgra[3] == 0xec && bgra[27] == 0)

            precondition(skin.sections["skin"]?["source"] == "skn")
            precondition(skin.image("vertical", section: "vertical", time: 0) != nil)
        }
        let vendor = file.deletingLastPathComponent().lastPathComponent == "Skins" && file.pathExtension == "skn"
        let stem = file.deletingPathExtension().lastPathComponent
        if vendor { try checkDuckling(skin, folder: folder, stem: stem) }
        if file.lastPathComponent == "status-logo.bps" {
            precondition(!StatusLayout(skin).logo.isEmpty)
        }
        print(file.lastPathComponent, skin.name)
        for wubi in vendor ? [false, true] : [false] {
            input.change(wubi)
            input.activate()
            let engine = input.engine!
            for letter in wubi ? "wqvb" : "nihao" { precondition(input.handle(event(String(letter)))) }
            for layout in 0..<(wubi ? 3 : 2) {
                minusOption(engine.ptr, wubi ? "layout" : "horizontal", Int32(layout))
                input.display()
                let prefix = vendor ? stem + (wubi ? "-wubi" : "-pinyin") : "skin-\(index)"
                try renderPanels("\(prefix)-\(layout)")
            }
            if vendor && stem == "Skin-A01" {
                let bar = NSApp.windows.compactMap { $0.contentView as? Surface }.first {
                    $0.status && $0.window?.isVisible == true
                }!
                precondition(bar.bounds.size == NSSize(width: 89, height: 23))
                let before = engine.state
                bar.hit?(NSPoint(x: 30, y: 12))
                precondition(engine.state.fullWidth != before.fullWidth)
                bar.hit?(NSPoint(x: 30, y: 12))
                bar.hit?(NSPoint(x: 46, y: 11))
                precondition(engine.state.punctuation != before.punctuation)
                bar.hit?(NSPoint(x: 46, y: 11))
                bar.hit?(NSPoint(x: 63, y: 10))
                precondition(engine.state.chinese != before.chinese && client.marked.isEmpty)
                bar.hit?(NSPoint(x: 63, y: 10))
                if wubi {
                    let count = engine.option("candidatesPerPage")
                    minusOption(engine.ptr, "candidatesPerPage", 5)
                    minusApply(engine.ptr, "")
                    for _ in 0..<2 { precondition(input.handle(event("g"))) }
                    try renderPanels("Skin-A01-gg")
                    try checkDucklingPanel(input, engine, skin)
                    minusOption(engine.ptr, "candidatesPerPage", Int32(count))
                    minusApply(engine.ptr, "")
                }
            }
            input.deactivate()
        }
        precondition(["vertical", "horizontal", "status"].contains { skin.image($0, section: $0, time: 0) != nil })
    }
}

func event(_ string: String, code: UInt16 = 0) -> NSEvent {
    NSEvent.keyEvent(
        with: .keyDown, location: .zero, modifierFlags: [], timestamp: 0, windowNumber: 0, context: nil,
        characters: string, charactersIgnoringModifiers: string, isARepeat: false, keyCode: code)!
}
final class TestClient: TextTarget {
    var text = "", marked = ""
    var selection: Int? { text.utf16.count + marked.utf16.count }
    var cursorRect = NSRect(x: 250, y: 250, width: 1, height: 20)
    func mark(_ value: String) { marked = value }
    func insert(_ value: String) {
        text += value
        marked = ""
    }
}

// Read back the same Metal pass as the window, without relying on a visible drawable.
func metalFrame(_ view: Surface, time: Double) throws -> CGImage {
    let scale = view.window?.backingScaleFactor ?? 1
    let width = Int(ceil(view.bounds.width * scale))
    let height = Int(ceil(view.bounds.height * scale))
    let descriptor = MTLTextureDescriptor.texture2DDescriptor(
        pixelFormat: .bgra8Unorm, width: width, height: height, mipmapped: false)
    descriptor.usage = .renderTarget
    descriptor.storageMode = .private
    let stride = (width * 4 + 255) & ~255
    guard let device = view.device, let target = device.makeTexture(descriptor: descriptor),
        let bytes = device.makeBuffer(length: stride * height, options: .storageModeShared),
        let command = view.encodeFrame(to: target, time: time), let blit = command.makeBlitCommandEncoder()
    else { throw CocoaError(.coderInvalidValue) }
    blit.copy(
        from: target, sourceSlice: 0, sourceLevel: 0, sourceOrigin: MTLOrigin(),
        sourceSize: MTLSize(width: width, height: height, depth: 1), to: bytes, destinationOffset: 0,
        destinationBytesPerRow: stride, destinationBytesPerImage: stride * height)
    blit.endEncoding()
    command.commit()
    command.waitUntilCompleted()
    if let error = command.error { throw error }
    let data = Data(bytes: bytes.contents(), count: bytes.length)
    guard let provider = CGDataProvider(data: data as CFData),
        let image = CGImage(
            width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: stride,
            space: CGColorSpace(name: CGColorSpace.sRGB)!,
            bitmapInfo: CGBitmapInfo(
                rawValue: CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.premultipliedFirst.rawValue),
            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)
    else { throw CocoaError(.fileReadCorruptFile) }
    return image
}

private func comparePanel(_ image: CGImage, _ reference: CGImage, name: String) throws {
    let width = image.width
    let height = image.height
    precondition(width == reference.width && height == reference.height && width > 1 && height > 1)
    func pixels(_ frame: CGImage) throws -> Data {
        guard
            let context = CGContext(
                data: nil, width: width, height: height, bitsPerComponent: 8,
                bytesPerRow: width * 4, space: CGColorSpace(name: CGColorSpace.sRGB)!,
                bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue), let bytes = context.data
        else { throw CocoaError(.fileReadCorruptFile) }
        context.draw(frame, in: CGRect(x: 0, y: 0, width: width, height: height))
        return Data(bytes: bytes, count: width * height * 4)
    }
    let gpu = try pixels(image)
    let cpu = try pixels(reference)
    var error = 0
    for i in gpu.indices { error += abs(Int(gpu[i]) - Int(cpu[i])) }
    precondition(error < 12 * gpu.count, "Metal output differs from Core Graphics for " + name)
    if name == "Skin-A01-gg-vertical" {
        let offsets = stride(from: 0, to: gpu.count, by: 4)
        precondition(offsets.contains { Int(gpu[$0]) > Int(gpu[$0 + 1]) + 70 }, "Missing red selection")
        precondition(offsets.contains { Int(gpu[$0 + 2]) > Int(gpu[$0]) + 100 }, "Missing blue composition")
    }
}

func renderPanels(_ prefix: String) throws {
    let views = NSApp.windows.filter { $0.isVisible }.compactMap { $0.contentView as? Surface }
    precondition(views.count == 2)
    for view in views {
        view.draw()
        let image = try metalFrame(view, time: 0)
        guard let reference = view.renderFrame(time: 0) else { throw CocoaError(.fileReadCorruptFile) }
        // Keep the same animation phase. Allow small differences in sampling and font smoothing.
        try comparePanel(image, reference, name: prefix + "-" + view.section)
        if let folder = ProcessInfo.processInfo.environment["MINUS_TEST_SNAPSHOT_DIR"] {
            let file = URL(fileURLWithPath: folder).appendingPathComponent("\(prefix)-\(view.section).png")
            try NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:])?.write(to: file)
        }
    }
}

func verifyParity(_ session: InputSession, _ target: TestClient, _ root: URL) throws {
    let engine = session.engine!
    let otherClient = TestClient()
    let other = InputSession(target: otherClient)
    target.text = ""
    precondition(session.handle(event("n")))
    precondition(session.action(MinusLanguage))
    precondition(target.marked.isEmpty && target.text.isEmpty && !engine.state.chinese)
    precondition(session.action(MinusWidth))
    other.activate()
    precondition(engine.state.chinese && !engine.state.fullWidth)
    session.activate()
    precondition(!engine.state.chinese && engine.state.fullWidth)
    precondition(session.action(MinusWidth) && session.action(MinusLanguage))
    for c in "nihao" { precondition(session.handle(event(String(c)))) }
    let items = session.hostRows()
    precondition(items.contains { $0.page > 0 })
    session.hostSelect("您好", commit: false)
    precondition(engine.state.selected == 1)
    session.hostSelect("您好", commit: true)
    precondition(target.text == "您好" && target.marked.isEmpty)
    target.text = ""
    session.isolate(true)
    precondition(session.isolated && session.engine !== engine && minusSource(session.engine!.ptr) == 0)
    for c in "nihao" { precondition(session.handle(event(String(c)))) }
    precondition(NSApp.windows.filter { $0.isVisible && $0.contentView is Surface }.count == 1)
    session.choose(0)
    precondition(target.text == "你好")
    session.isolate(false)
    precondition(session.engine === engine && engine.marked.isEmpty)
    for wubi in [false, true] {
        session.change(wubi)
        let e = session.engine!
        let panel = Preferences(e)
        precondition(panel.controls.count == e.options.count)
        panel.window?.orderFrontRegardless()
        RunLoop.current.run(until: Date().addingTimeInterval(0.06))
        let expected =
            wubi
            ? ["系统设置", "键盘设置", "界面设置", "第一码表", "词库管理", "基础码表"]
            : ["常规", "模糊音", "重码键", "重码显示", "打字习惯", "辅助码", "其他", "词库管理", "基础码表", "皮肤"]
        precondition(panel.tabs.tabViewItems.map { $0.label } == expected)
        for (index, name) in expected.enumerated() {
            panel.selectPage(name)
            try capture(panel, (wubi ? "wubi" : "pinyin") + "-page-\(index)")
        }
        panel.selectPage(expected[0])
        if wubi {
            panel.controls["commaSelection"]!.integerValue = 1
            panel.controls["commaPeriod"]!.integerValue = 1
            panel.refresh(panel.controls["commaSelection"])
            precondition(panel.controls["commaPeriod"]?.integerValue == 0)
            panel.selectPage("第一码表")
            for index in 0..<4 {
                panel.range.selectItem(at: index)
                panel.updateStats()
                precondition(panel.stats.stringValue.contains("词编码数") && panel.stats.stringValue.contains("重码率"))
            }
            try capture(panel, "wubi-settings")
        } else {
            let select = panel.controls["selectionKey"] as! RadioChoice
            select.buttons[3].performClick(nil)
            precondition(panel.controls["switchKey"]?.isEnabled == false)
            panel.controls["compose"]!.integerValue = 0
            panel.refresh(nil)
            precondition(panel.controls["forgetSentences"]?.isEnabled == false)
            try capture(panel, "pinyin-settings")
        }
        panel.controls["noDigitSelection"]!.integerValue = 1
        panel.refresh(nil)
        precondition(panel.controls["candidatesPerPage"]?.isEnabled == false)
        panel.selectPage("皮肤")
        precondition(panel.tabs.selectedTabViewItem?.label == (wubi ? "界面设置" : "皮肤"))
        precondition(panel.window?.attachedSheet == nil)
        if wubi { try capture(panel, "skin-settings") }
        panel.selectPage("词库管理")
        precondition(panel.names.isEmpty)
        panel.cancelChanges()
        precondition(e.option("noDigitSelection") == 0)
        try verifySettings(wubi, root)
    }
    session.change(false)
    let url = root.appendingPathComponent("invalid.scel")
    try Data("invalid".utf8).write(to: url)
    precondition(
        minusUpdateDictionary(engine.data.path, root.path, false, Int32(MinusImportCell), 0, url.path) == MinusInvalid)
    precondition(engine.cells()?.isEmpty == true)
    let test = Skin(folder: nil)
    test.sections = [
        "skin": ["source": "qpys"], "vertical": ["latin_size": "18", "latin_bold": "1", "code_latin_size": "12"],
    ]
    let font = test.font("vertical", code: false, size: 15, latin: true)
    precondition(font.pointSize == 24 && font.fontDescriptor.symbolicTraits.contains(.bold))
    precondition(test.font("vertical", code: true, size: 15, latin: true).pointSize == 16)
}

func capture(_ panel: Preferences, _ name: String) throws {
    guard let folder = ProcessInfo.processInfo.environment["MINUS_TEST_SNAPSHOT_DIR"],
        let view = panel.window?.contentView
    else { return }
    view.layoutSubtreeIfNeeded()
    panel.window?.displayIfNeeded()
    let bitmap = view.bitmapImageRepForCachingDisplay(in: view.bounds)!
    view.cacheDisplay(in: view.bounds, to: bitmap)
    // The cached view omits the window material. Back transparent system
    // controls with the current appearance so dark-mode captures are legible.
    let context = NSGraphicsContext(bitmapImageRep: bitmap)!.cgContext
    context.setBlendMode(.destinationOver)
    view.effectiveAppearance.performAsCurrentDrawingAppearance {
        context.setFillColor(NSColor.windowBackgroundColor.cgColor)
        context.fill(CGRect(x: 0, y: 0, width: bitmap.pixelsWide, height: bitmap.pixelsHigh))
    }
    try bitmap.representation(using: .png, properties: [:])!.write(
        to: URL(fileURLWithPath: folder).appendingPathComponent(name + ".png"))
}
