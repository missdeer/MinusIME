import Carbon.HIToolbox
import InputMethodKit

let support = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
    .appendingPathComponent("MinusIME")
let settingsDomain = "io.github.missdeer.inputmethod.MinusIME"
let imeDefaults =
    Bundle.main.bundleIdentifier == settingsDomain
    ? UserDefaults.standard : UserDefaults(suiteName: settingsDomain) ?? .standard
let modePrefix = settingsDomain + "."
let installedModes =
    (Bundle.main.infoDictionary?["ComponentInputModeDict"] as? [String: Any])?["tsVisibleInputModeOrderedArrayKey"]
    as? [String] ?? [modePrefix + "Pinyin", modePrefix + "Wubi"]
let unchanged = NSRange(location: NSNotFound, length: 0)

final class Engine {
    static var dataDirectory = Bundle.main.resourceURL?.appendingPathComponent("data")
    static var userDirectory = support
    let ptr: OpaquePointer
    let wubi: Bool
    let isolated: Bool
    let root: URL
    let data: URL
    private(set) var revision = 0
    private(set) var defaults = MinusModes()
    static let updates = DispatchQueue(label: "MinusIME.dictionary", qos: .userInitiated)
    static let changed = Notification.Name("MinusIME.DictionaryChanged")
    var options: [Option] { wubi ? wubiOptions : pinyinOptions }
    var name: String { wubi ? "五笔减减" : "拼音减减" }
    var defaultsKey: String { wubi ? "Wubi" : "Pinyin" }
    var state: MinusState { minusState(ptr) }
    var marked: String { String(cString: minusMarked(ptr)) }
    var committed: String { String(cString: minusCommitted(ptr)) }
    var horizontal: Bool { wubi ? option("layout") != 2 : option("horizontal") != 0 }
    var saveTimer: Timer?
    init?(_ wubi: Bool, root: URL = Engine.userDirectory, isolated: Bool = false) {
        guard let data = Engine.dataDirectory,
            let p = minusCreate(data.path, isolated ? "" : root.path, wubi)
        else { return nil }
        self.wubi = wubi
        self.root = root
        self.data = data
        self.isolated = isolated
        ptr = p
        if root == support {
            for (key, value) in imeDefaults.dictionary(forKey: defaultsKey) as? [String: Int] ?? [:] {
                minusOption(ptr, key, Int32(clamping: value))
            }
        }
        apply(root == support && !isolated ? imeDefaults.string(forKey: "auxFile") ?? "" : "")
    }
    func apply(_ aux: String) {
        revision += 1
        minusApply(ptr, aux)
        defaults = minusModes(ptr)
    }
    func cells() -> [String]? {
        let count = minusReadCells(ptr)
        guard count >= 0 else { return nil }
        return (0..<count).compactMap { minusCell(ptr, $0).map { String(cString: $0) } }
    }
    func resetComposition() {
        if let session = InputSession.active, session.engine === self { session.cancel() } else { minusBoundary(ptr) }
    }
    func reload() {
        resetComposition()
        minusReload(ptr)
        NotificationCenter.default.post(name: Self.changed, object: self)
        InputSession.active?.display()
    }
    var bases: [(index: Int32, title: String)] {
        (Int32(0)..<17).compactMap { index in
            minusBase(ptr, index).map { (index, String(cString: $0)) }
        }
    }
    private var pendingSource: Int32?
    func selectBase(_ index: Int32) {
        guard !isolated, minusBase(ptr, index) != nil else { return }
        pendingSource = index
        NSLog("MinusIME selecting base %@ %d", defaultsKey, index)
        update(MinusSelectBase, index: index) { error in
            guard self.pendingSource == index else { return }
            self.pendingSource = nil
            if let error {
                _ = alert(error)
            } else if minusSource(self.ptr) != index {
                _ = alert("基础码表未能切换，请重新选择。")
            } else {
                NSLog("MinusIME loaded base %@ %d", self.defaultsKey, index)
            }
        }
    }
    func update(_ action: Int, index: Int32 = 0, name: String = "", completion: @escaping (String?) -> Void) {
        guard !isolated else {
            completion("隔离模式下不能修改词库。")
            return
        }
        let path = data.path
        let user = root.path
        let scheme = wubi
        Self.updates.async {
            let result = Int(minusUpdateDictionary(path, user, scheme, Int32(action), index, name))
            DispatchQueue.main.async {
                switch result {
                case MinusSaved:
                    self.reload()
                    completion(nil)
                case MinusInvalid: completion("无法导入该文件。请检查细胞词库格式和内容。")
                case MinusDuplicate: completion("已导入同名词库。请先移除原词库。")
                default: completion("无法更新词库。请检查码表、目录权限或其他窗口是否正在更新。")
                }
            }
        }
    }
    deinit {
        flush()
        minusDestroy(ptr)
    }
    func option(_ key: String) -> Int { Int(minusOption(ptr, key, -1)) }
    func flush() {
        saveTimer?.invalidate()
        if !minusSave(ptr) { NSLog("减减输入法无法保存学习记录，将在下次上屏时重试") }
    }
    func scheduleSave() {
        saveTimer?.invalidate()
        saveTimer = Timer.scheduledTimer(withTimeInterval: 4, repeats: false) { [weak self] _ in self?.flush() }
    }
    func rows() -> [(Int, String, Bool)] {
        (0..<9).compactMap { i in
            var prediction = false
            guard let text = minusCandidate(ptr, Int32(i), &prediction) else { return nil }
            return (i, String(cString: text), prediction)
        }
    }
    @discardableResult func send(
        _ key: Int, ascii: UInt8 = 0, flags: NSEvent.ModifierFlags = [], repeated: Bool = false
    ) -> Bool {
        minusKey(
            ptr,
            MinusKey(
                key: Int32(key), ascii: ascii, shift: flags.contains(.shift), control: flags.contains(.control),
                alternate: !flags.intersection([.command, .option]).isEmpty, caps: flags.contains(.capsLock),
                repeated: repeated))
    }
}

// Keep IMK's remote proxy out of the composition and drawing code.
protocol TextTarget: AnyObject {
    var selection: Int? { get }
    var cursorRect: NSRect { get }
    func mark(_ text: String)
    func insert(_ text: String)
    func selectMode(_ id: String)
    var level: Int { get }
}
extension TextTarget {
    func selectMode(_ id: String) {}
    var level: Int { 0 }
}

// IMK's line-height query uses an index relative to the inline session.
// firstRect uses a document range. Both return AppKit screen coordinates.
enum CaretLocator {
    static func locate(
        length: Int, screens: [NSRect], line: (Int) -> NSRect,
        selection: () -> NSRange, marked: () -> NSRange, first: (NSRange) -> NSRect
    ) -> NSRect {
        func usable(_ value: NSRect) -> NSRect? {
            let rect = value.standardized
            guard rect.minX.isFinite, rect.minY.isFinite, rect.width.isFinite, rect.height.isFinite,
                rect.height > 1, rect.origin != .zero,
                screens.contains(where: { $0.contains(NSPoint(x: rect.minX, y: rect.midY)) && rect.height <= $0.height }
                )
            else { return nil }
            return rect
        }
        if let rect = usable(line(length)) { return rect }
        let selected = selection()
        if selected.location >= 0, selected.location != NSNotFound,
            let rect = usable(first(NSRange(location: selected.location, length: 0)))
        {
            return rect
        }
        if length > 0, let rect = usable(line(0)) { return rect }
        let range = marked()
        if range.location >= 0, range.location != NSNotFound, range.length >= 0,
            range.length < NSNotFound - range.location
        {
            let end = NSMaxRange(range)
            if end != selected.location, let rect = usable(first(NSRange(location: end, length: 0))) { return rect }
            if range.length > 0, let rect = usable(first(NSRange(location: end - 1, length: 1))) {
                return NSRect(x: rect.maxX, y: rect.minY, width: 0, height: rect.height)
            }
        }
        return .zero
    }
}

@objc(MinusInputController)
final class MinusInputController: IMKInputController, TextTarget {
    private lazy var input = InputSession(target: self)
    private var password = false
    var level: Int { Int(client()?.windowLevel() ?? 0) }
    func selectMode(_ id: String) { client()?.selectMode(id) }
    var selection: Int? { client()?.selectedRange().location }
    var cursorRect: NSRect {
        guard let client = client() else { return .zero }
        let length = input.hadMarked ? input.engine?.marked.utf16.count ?? 0 : 0
        return CaretLocator.locate(
            length: length, screens: NSScreen.screens.map(\.frame),
            line: { index in
                var rect = NSRect.zero
                _ = client.attributes(forCharacterIndex: index, lineHeightRectangle: &rect)
                return rect
            },
            selection: { client.selectedRange() },
            marked: { client.markedRange() },
            first: { client.firstRect(forCharacterRange: $0, actualRange: nil) })
    }
    func mark(_ text: String) {
        let line = NSUnderlineStyle.single.rawValue | NSUnderlineStyle.patternDot.rawValue
        let marked = NSAttributedString(string: text, attributes: [.underlineStyle: line])
        client()?.setMarkedText(
            marked, selectionRange: NSRange(location: text.utf16.count, length: 0), replacementRange: unchanged)
    }
    func insert(_ text: String) { client()?.insertText(text, replacementRange: unchanged) }
    override func recognizedEvents(_ sender: Any!) -> Int {
        Int(
            NSEvent.EventTypeMask.keyDown.rawValue | NSEvent.EventTypeMask.flagsChanged.rawValue
                | NSEvent.EventTypeMask.leftMouseDown.rawValue)
    }
    override func activateServer(_ sender: Any!) {
        if !password && !IsSecureEventInputEnabled() { input.activate() }
    }
    override func inputControllerWillClose() {
        input.deactivate()
        super.inputControllerWillClose()
    }
    override func hidePalettes() { if InputSession.active === input { input.hidePanels() } }
    override func showPreferences(_ sender: Any!) { input.showPreferences() }
    override func composedString(_ sender: Any!) -> Any! { input.hadMarked ? input.engine?.marked : "" }
    override func originalString(_ sender: Any!) -> NSAttributedString! {
        guard input.hadMarked, let e = input.engine, let raw = minusOriginal(e.ptr) else {
            return NSAttributedString(string: "")
        }
        return NSAttributedString(string: String(cString: raw))
    }
    override func candidates(_ sender: Any!) -> [Any]! { input.hostRows().map { $0.text } }
    override func candidateSelected(_ candidateString: NSAttributedString!) {
        if let value = candidateString?.string { input.hostSelect(value, commit: true) }
    }
    override func candidateSelectionChanged(_ candidateString: NSAttributedString!) {
        if let value = candidateString?.string { input.hostSelect(value, commit: false) }
    }
    override func value(forTag tag: Int, client sender: Any!) -> Any! {
        if tag == Int(kTextServiceInputModePropertyTag) {
            return password ? "com.apple.inputmethod.Password" : input.modeID
        }
        return super.value(forTag: tag, client: sender)
    }
    override func deactivateServer(_ sender: Any!) { input.deactivate() }
    override func commitComposition(_ sender: Any!) { input.commit() }
    override func handle(_ event: NSEvent!, client sender: Any!) -> Bool {
        guard let event, client() != nil else { return false }
        if password || IsSecureEventInputEnabled() {
            input.deactivate()
            return false
        }
        return input.handle(event)
    }
    override func setValue(_ value: Any!, forTag tag: Int, client sender: Any!) {
        guard tag == Int(kTextServiceInputModePropertyTag), let id = value as? String else {
            super.setValue(value, forTag: tag, client: sender)
            return
        }
        password = id == "com.apple.inputmethod.Password"
        if password {
            input.deactivate()
            return
        }
        if installedModes.contains(id) {
            input.change(id.hasSuffix(".Wubi"))
        } else if id == "com.apple.inputmethod.Roman", input.engine?.state.chinese == true {
            input.action(MinusLanguage)
        }
    }
    // IMK can request a menu through a controller other than the one owning
    // the composition. Keep the original items until the command comes back.
    private static var commandMenu: NSMenu?
    private static weak var menuSession: InputSession?
    private static weak var menuEngine: Engine?
    override func menu() -> NSMenu! {
        let session = InputSession.active ?? input
        Self.menuSession = session
        Self.menuEngine = session.engine
        Self.commandMenu = session.buildMenu(controller: self)
        return Self.commandMenu
    }

    @objc func menuCommand(_ sender: Any) {
        let info = sender as? [AnyHashable: Any]
        let selected = info?[kIMKCommandMenuItemName] ?? sender
        guard let menu = Self.commandMenu, let session = Self.menuSession, session.engine === Self.menuEngine,
            InputSession.active == nil || InputSession.active === session
        else { return }
        let item = selected as? NSMenuItem
        let name = item?.title ?? (selected as? String)
        let items = menu.items.filter { $0.action == #selector(menuCommand(_:)) }
        // A menu copied by the system may lose representedObject or its
        // target. Only dispatch commands from the menu we actually supplied.
        if let item, let original = items.first(where: { $0.tag == item.tag && $0.title == item.title }) {
            session.command(original)
        } else if let name {
            let matches = items.filter { $0.title == name }
            if matches.count == 1 { session.command(matches[0]) }
        }
    }
}

// IMK creates a controller per client. Only the active client owns the panels
// and the two learning sessions. A focus boundary clears all preedit/context.
final class InputSession: NSObject {
    weak var target: TextTarget?
    init(target: TextTarget) { self.target = target }
    static weak var active: InputSession?
    static let pinyin = Engine(false)
    static let wubi = Engine(true)
    static let panels = Panels()
    private var privateEngine: Engine?
    private(set) var isolated = false
    private var saved = [Bool: (revision: Int, modes: MinusModes)]()
    var modeID: String { modePrefix + (useWubi ? "Wubi" : "Pinyin") }
    func isolate(_ enabled: Bool) {
        guard enabled != isolated else { return }
        if Self.active === self { end() }
        isolated = enabled
        privateEngine = nil
        if Self.active === self {
            begin()
            display()
        }
    }
    var useWubi = installedModes.first?.hasSuffix(".Wubi") == true
    var engine: Engine? {
        if isolated {
            if privateEngine == nil { privateEngine = Engine(useWubi, isolated: true) }
            return privateEngine
        }
        return useWubi ? Self.wubi : Self.pinyin
    }
    var pending: UInt16?
    var hadMarked = false
    var caret: Int?
    private var lastRect = NSRect.zero
    private var tracking: Timer?
    private var awaitingCaretSince: TimeInterval?
    deinit { tracking?.invalidate() }
    var preferences: Preferences?
    func activate() {
        if Self.active !== self {
            Self.active?.end()
            Self.active = self
            begin()
        }
        display()
    }
    private func begin() {
        guard let e = engine else { return }
        // A client can disappear without deactivating its input controller.
        minusReload(e.ptr)
        if !isolated, e.root == support { Skin.refresh() }
        if !isolated, e.option("keepFocus") != 0, let old = saved[useWubi], old.revision == e.revision {
            minusRestoreModes(e.ptr, old.modes)
        } else {
            minusRestoreModes(e.ptr, e.defaults)
        }
    }
    func cancel() {
        pending = nil
        caret = nil
        if hadMarked { target?.mark("") }
        hadMarked = false
        if let e = engine { minusBoundary(e.ptr) }
        display()
    }
    func deactivate() {
        if Self.active === self {
            end()
            Self.active = nil
        }
    }
    func end() {
        pending = nil
        guard let e = engine else { return }
        if !isolated { saved[useWubi] = (e.revision, minusModes(e.ptr)) }
        if hadMarked { finish(e, commit: false) }
        e.flush()
        minusBoundary(e.ptr)
        caret = nil
        hidePanels()
        privateEngine = nil
    }
    func change(_ value: Bool) {
        guard installedModes.contains(modePrefix + (value ? "Wubi" : "Pinyin")), useWubi != value else { return }
        if Self.active === self { end() }
        privateEngine = nil
        useWubi = value
        if Self.active === self { begin() }
        display()
    }
    func commit() {
        if Self.active === self, let e = engine, hadMarked {
            finish(e, commit: true)
            display()
        }
    }
    func finish(_ e: Engine, commit: Bool) {
        e.send(commit ? MinusCommit : MinusCancel)
        publish(e)
    }
    func publish(_ e: Engine) {
        guard let client = target else { return }
        let marked = e.marked
        let committed = e.committed
        let previous = hadMarked
        hadMarked = !marked.isEmpty
        if !committed.isEmpty {
            client.insert(committed)
            e.scheduleSave()
        } else if previous && marked.isEmpty {
            client.mark("")
        }
        if !marked.isEmpty {
            client.mark(marked)
        }
        if e.state.beep != 0 {
            if e.option("wave") == 1, let sound = NSSound(named: e.state.beep == 2 ? "Pop" : "Funk") {
                sound.play()
            } else {
                NSSound.beep()
            }
        }
        caret = client.selection
    }
    private static func fallbackRect() -> NSRect {
        let mouse = NSEvent.mouseLocation
        if mouse != .zero { return NSRect(origin: mouse, size: NSSize(width: 1, height: 1)) }
        let screen = NSScreen.main?.visibleFrame ?? .zero
        return NSRect(x: screen.midX, y: screen.midY, width: 1, height: 1)
    }
    private func stopTracking() {
        tracking?.invalidate()
        tracking = nil
        lastRect = .zero
        awaitingCaretSince = nil
    }
    func hidePanels() {
        stopTracking()
        Self.panels.hide()
    }
    func display() {
        guard Self.active === self, let e = engine else { return }
        if hadMarked && (e.isolated || e.option("followCaret") == 1), let client = target {
            let rect = client.cursorRect
            if rect != .zero {
                if awaitingCaretSince != nil { tracking?.invalidate() }
                lastRect = rect
                awaitingCaretSince = nil
            } else if lastRect == .zero && awaitingCaretSince == nil {
                awaitingCaretSince = ProcessInfo.processInfo.systemUptime
            }
            // Clients can finish layout after setMarkedText returns. Track
            // subsequent scrolling too, without repainting a stationary panel.
            if tracking?.isValid != true {
                tracking = Timer.scheduledTimer(withTimeInterval: lastRect == .zero ? 1.0 / 60 : 0.1, repeats: true) {
                    [weak self] timer in
                    guard let self, Self.active === self, self.hadMarked, let client = self.target,
                        let engine = self.engine
                    else {
                        timer.invalidate()
                        return
                    }
                    guard !IsSecureEventInputEnabled() else {
                        self.hidePanels()
                        return
                    }
                    let rect = client.cursorRect
                    guard timer.isValid else { return }
                    if let start = self.awaitingCaretSince {
                        // Defer ordering the panel on screen until the client
                        // finishes layout. Some hosts never report a caret.
                        guard rect != .zero || ProcessInfo.processInfo.systemUptime - start >= 0.25 else { return }
                        timer.invalidate()
                        self.awaitingCaretSince = nil
                        self.lastRect = rect == .zero ? Self.fallbackRect() : rect
                        self.display()
                    } else if rect != .zero, rect != self.lastRect {
                        self.lastRect = rect
                        Self.panels.show(engine, at: rect, controller: self)
                    }
                }
            }
        } else {
            stopTracking()
        }
        Self.panels.show(e, at: lastRect, controller: self)
    }
    @discardableResult func action(_ key: Int) -> Bool {
        guard let e = engine, Self.active === self else { return false }
        let handled = e.send(key)
        if handled {
            publish(e)
            display()
        }
        return handled
    }
    func choose(_ row: Int) {
        guard Self.active === self, let e = engine, minusChoose(e.ptr, Int32(row)) else { return }
        publish(e)
        display()
    }
    func hostRows() -> [(page: Int32, row: Int32, text: String)] {
        guard Self.active === self, hadMarked, let e = engine else { return [] }
        return (0..<e.state.pages).flatMap { page in
            (0..<Int32(9)).compactMap { row in
                minusRawCandidate(e.ptr, page, row).map { (page, row, String(cString: $0)) }
            }
        }
    }
    func hostSelect(_ text: String, commit: Bool) {
        guard let e = engine, let match = hostRows().first(where: { $0.text == text }),
            minusFocusCandidate(e.ptr, match.page, match.row)
        else { return }
        if commit { choose(Int(match.row)) } else { display() }
    }
    func handle(_ event: NSEvent) -> Bool {
        if Self.active !== self { activate() }
        guard let e = engine else { return false }
        if event.type == .leftMouseDown {
            cancel()
            return false
        }
        let flags = event.modifierFlags
        let code = event.keyCode
        if event.type == .flagsChanged {
            let sides: [UInt16: Int] = [56: MinusLeftShift, 60: MinusRightShift, 59: MinusLeftCtrl, 62: MinusRightCtrl]
            guard let key = sides[code] else {
                pending = nil
                return false
            }
            let relevant: NSEvent.ModifierFlags = code == 56 || code == 60 ? .shift : .control
            let held = flags.intersection([.shift, .control, .command, .option])
            if held == relevant {
                pending = code
                return false
            }
            defer { pending = nil }
            return held.isEmpty && pending == code && action(key)
        }
        pending = nil
        guard event.type == .keyDown else { return false }
        if let caret, let client = target, client.selection != caret {
            cancel()
        }
        let special: [UInt16: Int] = [
            51: 8, 48: 9, 36: 13, 76: 13, 53: 27, 49: 32, 116: MinusPrevious, 121: MinusNext, 126: MinusUp,
            125: MinusDown,
        ]
        // Only single printable ASCII characters are part of the input alphabet.
        let plain = event.charactersIgnoringModifiers.flatMap { $0.utf8.count == 1 ? $0.utf8.first : nil } ?? 0
        let logical = special[code] ?? Int((97...122).contains(plain) ? plain - 32 : plain)
        let result = e.send(
            logical, ascii: event.characters.flatMap { $0.utf8.count == 1 ? $0.utf8.first : nil } ?? 0, flags: flags,
            repeated: event.isARepeat)
        if result || hadMarked || !e.committed.isEmpty {
            publish(e)
            display()
        }
        if !result { caret = nil }
        return result
    }

}
