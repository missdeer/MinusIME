import InputMethodKit

func verifyInputMenu(_ session: InputSession, _ client: TestClient) throws {
    let server = IMKServer(
        name: "MinusInputTest_" + UUID().uuidString, bundleIdentifier: "io.github.missdeer.MinusInputTest")!
    let controller = MinusInputController(server: server, delegate: nil, client: nil)!
    let receiver = MinusInputController(server: server, delegate: nil, client: nil)!
    func choose(_ id: String) {
        let menu = controller.menu()!
        precondition(menu.items.allSatisfy { $0.submenu == nil })
        let source = menu.items.first { $0.representedObject as? String == id }!
        precondition(source.target === controller && source.tag > 0)
        let copy = NSMenuItem(title: source.title, action: source.action, keyEquivalent: "")
        copy.tag = source.tag
        receiver.doCommand(by: copy.action, command: [kIMKCommandMenuItemName: copy])
    }
    func localBases() -> NSMenu {
        session.buildMenu().item(withTitle: "基础码表")!.submenu!
    }
    func pick(_ menu: NSMenu, _ id: String) {
        let index = menu.items.firstIndex { $0.representedObject as? String == id }!
        menu.performActionForItem(at: index)
    }
    func settings(_ id: String, _ title: String) -> Preferences {
        choose(id)
        let panel = session.preferences!
        precondition(panel.window?.isVisible == true && panel.tabs.selectedTabViewItem?.label == title)
        precondition(panel.window?.attachedSheet == nil)
        return panel
    }
    choose("wubi")
    let engine = session.engine!
    precondition(engine.wubi)
    choose("horizontal")
    precondition(engine.horizontal)
    choose("vertical")
    precondition(!engine.horizontal)
    let width = engine.state.fullWidth
    choose("width")
    precondition(engine.state.fullWidth != width)
    let local = session.buildMenu()
    local.performActionForItem(at: local.items.firstIndex { $0.representedObject as? String == "width" }!)
    precondition(engine.state.fullWidth == width)
    // Identical display names must still select the folder that was clicked.
    for name in ["A", "B"] {
        let folder = engine.root.appendingPathComponent("skins").appendingPathComponent(name)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        try "[skin]\nversion=2\nname=测试皮肤\nfile=\(name).skn\n".write(
            to: folder.appendingPathComponent("skin.ini"), atomically: true, encoding: .utf8)
    }
    let panel = settings("styles", "界面设置")
    func selectSkin(_ panel: Preferences, _ name: String) {
        let index = panel.skins.firstIndex { $0.folder?.lastPathComponent == name }!
        panel.styles.selectRowIndexes(IndexSet(integer: index), byExtendingSelection: false)
    }
    selectSkin(panel, "B")
    precondition(settings("chooseBase", "基础码表") === panel)
    precondition(settings("stats", "第一码表") === panel)
    precondition(settings("cells", "词库管理") === panel)
    precondition(settings("styles", "界面设置") === panel)
    panel.apply()
    precondition(Skin.current.folder?.lastPathComponent == "B")
    let next = settings("styles", "界面设置")
    precondition(next.skins[next.styles.selectedRow].folder?.lastPathComponent == "B")
    selectSkin(next, "A")
    next.cancelChanges()
    precondition(Skin.current.folder?.lastPathComponent == "B")
    let skins = session.buildMenu().item(withTitle: "皮肤")!.submenu!
    precondition(skins.items.first { $0.state == .on }?.representedObject as? String == "useB")
    pick(skins, "useA")
    precondition(Skin.current.folder?.lastPathComponent == "A")
    pick(skins, "default")
    precondition(Skin.current.folder == nil)
    let originalStats = String(cString: minusStats(engine.ptr, 3))
    for wubi in [true, false] {
        if !wubi { choose("pinyin") }
        let current = session.engine!
        precondition(current.wubi == wubi)
        if !wubi { settings("styles", "皮肤").cancelChanges() }
        let items = localBases().items
        precondition(items.count == (wubi ? 15 : 6))
        let picker = settings("chooseBase", "基础码表")
        precondition(picker.baseChoice.buttons.map { "base\($0.tag)" } == items.map { $0.representedObject as! String })
        precondition(picker.baseChoice.integerValue == 0)
        picker.baseChoice.buttons[1].performClick(nil)
        precondition(picker.baseChoice.integerValue == 1)
        picker.cancelChanges()
        precondition(minusSource(current.ptr) == 0)
        // Exercise settings for QQ and the last source, including sparse Wubi IDs.
        for entry in Array(items.dropFirst()) + [items[0]] {
            let id = entry.representedObject as! String
            let index = Int32(id.dropFirst(4))!
            precondition(session.handle(event(wubi ? "g" : "n")))
            if index == 1 || entry === items.last {
                let page = settings("chooseBase", "基础码表")
                precondition(page.baseChoice.integerValue == Int(minusSource(current.ptr)))
                page.baseChoice.buttons.first { $0.tag == Int(index) }!.performClick(nil)
                page.apply()
            } else {
                pick(localBases(), id)
            }
            let deadline = Date().addingTimeInterval(20)
            while minusSource(current.ptr) != index && Date() < deadline {
                RunLoop.current.run(until: Date().addingTimeInterval(0.01))
            }
            precondition(minusSource(current.ptr) == index && client.marked.isEmpty)
            if wubi && (index == 1 || index == 0) {
                let loaded = String(cString: minusStats(current.ptr, 3))
                precondition((loaded == originalStats) == (index == 0))
            }
            let reopened = Engine(wubi, root: current.root)!
            precondition(minusSource(reopened.ptr) == index)
            let checked = localBases().items.filter { $0.state == .on }
            precondition(checked.count == 1 && checked[0].representedObject as? String == id)
        }
    }
    withExtendedLifetime(server) {}
}

func verifyCaret(_ session: InputSession, _ client: TestClient) {
    let screens = [NSRect(x: -1200, y: 0, width: 1200, height: 720), NSRect(x: 0, y: 0, width: 1024, height: 768)]
    let rect = NSRect(x: -400, y: 200, width: 0, height: 16)
    let missing = NSRange(location: NSNotFound, length: NSNotFound)
    let inline = CaretLocator.locate(
        length: 3, screens: screens, line: { $0 == 3 ? rect : .zero },
        selection: { missing }, marked: { missing }, first: { _ in .zero })
    precondition(inline == rect)
    let document = CaretLocator.locate(
        length: 3, screens: screens, line: { _ in NSRect(x: 8000, y: 0, width: 2, height: 16) },
        selection: { NSRange(location: 98, length: 0) }, marked: { missing },
        first: { $0.location == 98 ? rect : .zero })
    precondition(document == rect)
    let placeholder = CaretLocator.locate(
        length: 2, screens: screens, line: { _ in NSRect(x: 1, y: 1, width: 1, height: 1) },
        selection: { missing }, marked: { missing }, first: { _ in .zero })
    precondition(placeholder == .zero)
    let stale = CaretLocator.locate(
        length: 3, screens: screens, line: { _ in .zero },
        selection: { missing }, marked: { missing }, first: { _ in rect })
    precondition(stale == .zero)
    let screen = NSScreen.main!.visibleFrame
    let origin = NSPoint(x: floor(screen.minX + 40), y: floor(screen.midY))
    let previous = client.cursorRect
    defer { client.cursorRect = previous }
    client.cursorRect = .zero
    precondition(session.handle(event("n")))
    RunLoop.current.run(until: Date().addingTimeInterval(0.04))
    precondition(!NSApp.windows.contains { $0.isVisible && ($0.contentView as? Surface)?.status == false })
    client.cursorRect = NSRect(origin: origin, size: NSSize(width: 0, height: 20))
    RunLoop.current.run(until: Date().addingTimeInterval(0.09))
    let popup = NSApp.windows.first { $0.isVisible && ($0.contentView as? Surface)?.status == false }!
    precondition(abs(popup.frame.minX - origin.x) < 2 && abs(popup.frame.maxY - origin.y + 4) < 2)
    client.cursorRect = .zero
    session.display()
    precondition(abs(popup.frame.minX - origin.x) < 2)
    client.cursorRect = NSRect(x: origin.x + 100, y: screen.minY + 2, width: 1, height: 20)
    let deadline = Date().addingTimeInterval(1)
    while popup.frame.minX < origin.x + 50 && Date() < deadline {
        RunLoop.current.run(until: Date().addingTimeInterval(0.02))
    }
    precondition(abs(popup.frame.minX - origin.x - 100) < 2 && popup.frame.minY >= client.cursorRect.maxY)
    let engine = session.engine!
    minusOption(engine.ptr, "followCaret", 0)
    session.display()
    let fixed = popup.frame
    client.cursorRect = previous
    session.display()
    precondition(popup.frame == fixed)
    minusOption(engine.ptr, "followCaret", 1)
    session.action(MinusCancel)
    precondition(!popup.isVisible)
}

func verifyInputIcons() {
    let resources = Engine.dataDirectory!.deletingLastPathComponent()
    let bundle = Bundle(url: resources.deletingLastPathComponent().deletingLastPathComponent())!
    let modes = bundle.object(forInfoDictionaryKey: "ComponentInputModeDict") as! [String: Any]
    let items = modes["tsInputModeListKey"] as! [String: [String: Any]]
    precondition(items.count == 2)
    precondition(bundle.localizedString(forKey: "CFBundleName", value: nil, table: "InfoPlist") == "减减输入法")
    for item in items.values {
        let file = item["tsInputModeMenuIconFileKey"] as! String
        let icon = NSImage(contentsOf: resources.appendingPathComponent(file))!
        precondition(icon.size == NSSize(width: 22, height: 16))
        for scale in [1, 2] {
            let width = 22 * scale
            let height = 16 * scale
            let bitmap = NSBitmapImageRep(
                bitmapDataPlanes: nil, pixelsWide: width, pixelsHigh: height, bitsPerSample: 8,
                samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0,
                bitsPerPixel: 0)!
            NSGraphicsContext.saveGraphicsState()
            NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: bitmap)
            icon.draw(in: NSRect(x: 0, y: 0, width: width, height: height))
            NSGraphicsContext.restoreGraphicsState()
            let pixels = (0..<height).flatMap { y in (0..<width).map { x in bitmap.colorAt(x: x, y: y)!.alphaComponent }
            }
            let ink = pixels.filter { $0 > 0.5 }.count
            precondition(ink > pixels.count / 2 && ink < pixels.count * 9 / 10)
            precondition(pixels[0] < 0.2 && pixels[width + width / 2] > 0.8)
            if let dir = ProcessInfo.processInfo.environment["MINUS_TEST_SNAPSHOT_DIR"] {
                let url = URL(fileURLWithPath: dir).appendingPathComponent(file).deletingPathExtension()
                    .appendingPathExtension("\(scale)x.png")
                try! bitmap.representation(using: .png, properties: [:])!.write(to: url)
            }
        }
        precondition(item["tsInputModePaletteIconFileKey"] as? String == file)
        precondition(item["tsInputModeAlternateMenuIconFileKey"] as? String == file)
    }
}

private final class ViewClient: TextTarget {
    let text = NSTextView(frame: NSRect(x: 0, y: 0, width: 360, height: 120))
    var selection: Int? { text.selectedRange.location }
    var cursorRect: NSRect {
        CaretLocator.locate(
            length: text.markedRange().length, screens: NSScreen.screens.map(\.frame),
            line: { _ in .zero }, selection: { self.text.selectedRange },
            marked: { self.text.markedRange() },
            first: { self.text.firstRect(forCharacterRange: $0, actualRange: nil) })
    }
    func mark(_ value: String) {
        text.setMarkedText(
            value, selectedRange: NSRange(location: value.utf16.count, length: 0),
            replacementRange: unchanged)
    }
    func insert(_ value: String) { text.insertText(value, replacementRange: unchanged) }
}

func verifyTextViewTracking() {
    let client = ViewClient()
    let screen = NSScreen.main!.visibleFrame
    let host = NSWindow(contentRect: client.text.frame, styleMask: [.borderless], backing: .buffered, defer: false)
    host.contentView = client.text
    host.setFrameOrigin(NSPoint(x: screen.minX + 40, y: screen.midY))
    client.text.string = "AppKit\n测试文本  "
    client.text.setSelectedRange(NSRange(location: client.text.string.utf16.count, length: 0))
    let session = InputSession(target: client)
    session.activate()
    defer { session.deactivate() }
    precondition(session.handle(event("n")))
    let popup = NSApp.windows.first { $0.isVisible && ($0.contentView as? Surface)?.status == false }!
    let before = client.cursorRect
    precondition(before != .zero && abs(popup.frame.minX - before.minX) < 2)
    host.setFrameOrigin(NSPoint(x: host.frame.minX + 80, y: host.frame.minY - 30))
    let after = client.cursorRect
    precondition(abs(after.minX - before.minX - 80) < 2)
    let deadline = Date().addingTimeInterval(1)
    while abs(popup.frame.minX - after.minX) >= 2 && Date() < deadline {
        RunLoop.current.run(until: Date().addingTimeInterval(0.02))
    }
    precondition(abs(popup.frame.minX - after.minX) < 2 && abs(popup.frame.maxY - after.minY + 4) < 2)
    session.action(MinusCancel)
}

func verifySettings(_ wubi: Bool, _ root: URL) throws {
    let engine = Engine(wubi, root: root)!
    let prefs = Preferences(engine)
    let capacity = prefs.controls["candidatesPerPage"] as! NumberChoice
    capacity.integerValue = 8
    prefs.controls["noDigitSelection"]?.integerValue = 1
    prefs.refresh(nil)
    precondition(!capacity.isEnabled)
    if wubi { precondition(capacity.integerValue == 3) }
    prefs.controls["noDigitSelection"]?.integerValue = 0
    prefs.refresh(nil)
    precondition(capacity.isEnabled && capacity.integerValue == 8)
    if wubi {
        let order = prefs.controls["order"] as! RadioChoice
        precondition(order.buttons.map(\.tag) == [1, 2, 3, 0])
        order.buttons[1].performClick(nil)
        prefs.controls["noShiftSelection"]?.integerValue = 0
        prefs.controls["muteErrors"]?.integerValue = 1
        prefs.controls["layout"]?.integerValue = 1
    } else {
        let mode = prefs.controls["longMode"] as! RadioChoice
        mode.buttons[2].performClick(nil)
        precondition(prefs.controls["longStart"]?.isEnabled == false)
        prefs.controls["otherPage"]?.integerValue = 5
    }
    prefs.apply()
    precondition(engine.option("candidatesPerPage") == 8)
    if wubi {
        precondition(
            engine.option("order") == 2 && engine.option("noShiftSelection") == 1 && engine.option("muteErrors") == 0
                && engine.option("layout") == 1)
    } else {
        precondition(engine.option("longMode") == 2 && engine.option("otherPage") == 5)
    }
}
