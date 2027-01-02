import AppKit

struct Option {
    let key: String, title: String, choices: [String]
    let range: ClosedRange<Int>?
    init(_ key: String, _ label: String, _ range: ClosedRange<Int>? = nil) {
        let parts = label.components(separatedBy: "|")
        self.key = key
        title = parts[0]
        choices = Array(parts.dropFirst())
        self.range = range
    }
}
func alert(_ message: String, confirm: Bool = false) -> Bool {
    let dialog = NSAlert()
    dialog.messageText = message
    dialog.addButton(withTitle: "确定")
    if confirm { dialog.addButton(withTitle: "取消") }
    if confirm { dialog.buttons.last?.keyEquivalent = "\u{1b}" }
    return dialog.runModal() == .alertFirstButtonReturn
}

final class Preferences: NSWindowController, NSTableViewDataSource, NSTableViewDelegate, NSTabViewDelegate {
    let engine: Engine
    let tabs = NSTabView()
    var controls = [String: NSControl]()
    let auxiliary = NSPopUpButton()
    let range = NSPopUpButton()
    let stats = NSTextField(wrappingLabelWithString: "")
    let table = NSTableView()
    let remove = NSButton()
    var names = [String]()
    let styles = NSTableView()
    let baseChoice = RadioChoice()
    private var initialBase: Int32 = 0
    let preview = NSImageView()
    let author = NSTextField(wrappingLabelWithString: "")
    var skins = [Skin]()
    var initialSkin: URL?
    private var oldCapacity: Int?
    private let cellInfo = NSTextField(labelWithString: "")
    init(_ e: Engine) {
        engine = e
        let window = NSPanel(
            contentRect: NSRect(x: 0, y: 0, width: 772, height: 570), styleMask: [.titled, .closable],
            backing: .buffered, defer: false)
        super.init(window: window)
        window.title = e.name + "设置"
        window.hidesOnDeactivate = false
        window.isReleasedWhenClosed = false
        window.center()
        tabs.frame = NSRect(x: 12, y: 50, width: 748, height: 508)
        window.contentView?.addSubview(tabs)
        if e.wubi { wubiPages() } else { pinyinPages() }
        addCells()
        addBases()
        if !engine.wubi { addSkins(SettingsPage("皮肤", owner: self)) }
        tabs.delegate = self
        refresh(nil)
        let buttons = window.contentView!
        button("取消", buttons, 658, 9, #selector(cancelChanges), 94).keyEquivalent = "\u{1b}"
        button("确定", buttons, 553, 9, #selector(apply), 94).keyEquivalent = "\r"
        NotificationCenter.default.addObserver(
            self, selector: #selector(reloadCells), name: Engine.changed, object: nil)
        NotificationCenter.default.addObserver(self, selector: #selector(reloadSkins), name: Skin.changed, object: nil)
    }
    required init?(coder: NSCoder) { fatalError() }
    func inverted(_ key: String) -> Bool {
        engine.wubi && (key == "muteErrors" || key == "noShiftSelection")
    }
    func addAuxiliary(_ page: SettingsPage) {
        let folder = engine.root.appendingPathComponent("fzm")
        try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        auxiliary.addItems(
            withTitles: (try? FileManager.default.contentsOfDirectory(atPath: folder.path).filter {
                $0.hasSuffix(".txt")
            }.sorted()) ?? [])
        if let file = imeDefaults.string(forKey: "auxFile") { auxiliary.selectItem(withTitle: file) }
        page.place(auxiliary, 24, 169, 192, 15)
        page.button("打开辅助码目录", 219, 169, 90, #selector(openDirectory))
    }
    @discardableResult private func button(
        _ title: String, _ page: NSView, _ x: CGFloat, _ y: CGFloat, _ action: Selector, _ width: CGFloat = 168
    ) -> NSButton {
        let b = NSButton(title: title, target: self, action: action)
        b.frame = NSRect(x: x, y: y, width: width, height: 32)
        page.addSubview(b)
        return b
    }
    func selectPage(_ name: String) {
        let title = name == "皮肤" && engine.wubi ? "界面设置" : name
        if let tab = tabs.tabViewItems.first(where: { $0.label == title }) { tabs.selectTabViewItem(tab) }
    }
    func tabView(_ tabView: NSTabView, didSelect tabViewItem: NSTabViewItem?) {
        if tabViewItem?.label == "第一码表" { updateStats() }
    }
    private func enabled(_ key: String) -> Bool { controls[key]?.integerValue == 1 }
    @objc func refresh(_ sender: NSControl?) {
        for (key, parent) in [
            "arabicFirst": "chineseNumbers", "forgetSentences": "compose", "vSpaces": "vEnglish",
            "phrasePages": "limitPages", "fullPhrases": "phrases",
        ] {
            controls[key]?.isEnabled = enabled(parent)
        }
        auxiliary.isEnabled = enabled("customAux")
        let fixed = enabled("noDigitSelection")
        for key in ["candidatesPerPage", "otherPage"] { controls[key]?.isEnabled = !fixed }
        if engine.wubi {
            if let page = controls["candidatesPerPage"] {
                if fixed {
                    oldCapacity = oldCapacity ?? page.integerValue
                    page.integerValue = 3
                } else if let oldCapacity {
                    page.integerValue = oldCapacity
                    self.oldCapacity = nil
                }
            }
            for (key, other) in [("commaPeriod", "commaSelection"), ("commaSelection", "commaPeriod")]
            where sender === controls[key] && enabled(key) { controls[other]?.integerValue = 0 }
        } else {
            let long = controls["longMode"]?.integerValue != 2
            for key in ["longStart", "longPosition", "longCount"] { controls[key]?.isEnabled = long }
            if let selection = controls["selectionKey"], let toggle = controls["switchKey"] as? RadioChoice {
                let i = selection.integerValue
                if i == 3 { toggle.integerValue = 0 } else if i == toggle.integerValue { toggle.integerValue = 2 }
                for button in toggle.buttons { button.isEnabled = i != 3 && (i == 2 || button.tag != i) }
                controls["commitOnSwitch"]?.isEnabled = toggle.integerValue != 2
            }
        }
    }
    @objc func openDirectory() { NSWorkspace.shared.open(engine.root.appendingPathComponent("fzm")) }
    @objc func cancelChanges() { close() }
    @objc func apply() {
        var values = [String: Int]()
        for item in engine.options {
            guard let c = controls[item.key] else { continue }
            let value = (c as? NSPopUpButton)?.indexOfSelectedItem ?? c.integerValue
            values[item.key] = inverted(item.key) ? 1 - value : value
        }
        if let oldCapacity { values["candidatesPerPage"] = oldCapacity }
        if values["customAux"] == 1 && auxiliary.titleOfSelectedItem == nil {
            _ = alert("请先在辅助码目录添加 .txt 文件，然后重新打开设置。")
            return
        }
        let aux = auxiliary.titleOfSelectedItem ?? ""
        let persisted = engine.root == support
        let changed =
            values.contains { $0.key != "horizontal" && $0.key != "layout" && engine.option($0.key) != $0.value }
            || (!engine.wubi && persisted && aux != (imeDefaults.string(forKey: "auxFile") ?? ""))
        if changed { engine.resetComposition() }
        for (key, value) in values { minusOption(engine.ptr, key, Int32(value)) }
        if persisted {
            if !engine.wubi { imeDefaults.set(aux, forKey: "auxFile") }
            imeDefaults.set(values, forKey: engine.defaultsKey)
        }
        if changed { engine.apply(aux) }
        if let selected = baseChoice.buttons.first(where: { $0.state == .on }), selected.tag != Int(initialBase) {
            engine.selectBase(Int32(selected.tag))
        }
        if skins.indices.contains(styles.selectedRow) {
            let skin = skins[styles.selectedRow]
            if skin.folder?.lastPathComponent != initialSkin?.lastPathComponent {
                Skin.activate(skin, persist: persisted)
            }
        }
        close()
        InputSession.active?.display()
    }

    func addManagement(_ page: SettingsPage) {
        range.addItems(withTitles: ["常用字", "GBK", "GB18030", "全部"])
        range.target = self
        range.action = #selector(updateStats)
        page.place(range, 232, 138, 71, 15)
        page.place(stats, 15, 139, 216, 48)
        page.button("导出词条…", 16, 19, 80, #selector(manage(_:))).tag = 3
        page.button("导入词条…", 110, 19, 80, #selector(manage(_:))).tag = 0
        for (i, title) in ["删除所有词条…", "删除所有符号…", "恢复原表词条和符号"].enumerated() {
            page.button(title, 16, 59 + CGFloat(i) * 20, 174, #selector(manage(_:))).tag = i + 6
        }
        let menu = NSPopUpButton(frame: .zero, pullsDown: true)
        menu.addItem(withTitle: "高级管理")
        for (title, tag) in [("导出三重简码…", 4), ("导入三重简码…", 1), ("导出常用字表…", 5), ("导入常用字表…", 2)] {
            if tag == 5 { menu.menu?.addItem(.separator()) }
            let entry = menu.menu!.addItem(withTitle: title, action: #selector(manage(_:)), keyEquivalent: "")
            entry.target = self
            entry.tag = tag
        }
        page.place(menu, 207, 6, 104, 17)
    }
    @objc func updateStats() {
        stats.stringValue =
            minusStats(engine.ptr, Int32(range.indexOfSelectedItem)).map { String(cString: $0) } ?? "无法读取码表。"
    }
    @objc func manage(_ sender: Any) {
        guard let tag = (sender as? NSButton)?.tag ?? (sender as? NSMenuItem)?.tag else { return }
        let action = tag < 3 ? MinusImport : tag < 6 ? MinusExport : tag < 8 ? MinusDelete : MinusRestore
        editTable(engine, action: action, list: Int32(tag == 8 ? 0 : tag % 3))
    }
    private func addCells() {
        let page = SettingsPage("词库管理", owner: self)
        page.text("已导入的细胞词库", 8, 7, 302, 12)
        let scroll = NSScrollView(frame: page.rect(8, 22, 302, 108))
        let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier("cell"))
        column.width = scroll.frame.width - 20
        table.headerView = nil
        table.addTableColumn(column)
        table.delegate = self
        table.dataSource = self
        table.usesAlternatingRowBackgroundColors = true
        scroll.documentView = table
        scroll.hasVerticalScroller = true
        scroll.borderType = .bezelBorder
        page.addSubview(scroll)
        page.button("导入…", 194, 137, 55, #selector(importCell))
        remove.title = "移除"
        remove.bezelStyle = .rounded
        remove.target = self
        remove.action = #selector(removeCell)
        page.place(remove, 255, 137, 55, 17)
        page.place(cellInfo, 8, 140, 182, 16)
        reloadCells()
    }
    @objc func reloadCells() {
        let source = minusSource(engine.ptr)
        if source != initialBase {
            initialBase = source
            baseChoice.integerValue = Int(source)
        }
        let cells = engine.cells()
        names = cells ?? []
        cellInfo.stringValue = cells == nil ? "无法读取词库导入记录。" : "共 \(names.count) 份词库。导入和移除立即生效。"
        table.reloadData()
        remove.isEnabled = false
        if tabs.selectedTabViewItem?.label == "第一码表" { updateStats() }
    }
    func numberOfRows(in tableView: NSTableView) -> Int { tableView === styles ? skins.count : names.count }
    func tableView(_ tableView: NSTableView, objectValueFor tableColumn: NSTableColumn?, row: Int) -> Any? {
        if tableView === styles, skins.indices.contains(row) {
            let skin = skins[row]
            return tableColumn?.identifier.rawValue == "name" ? skin.name : (skin.sections["skin"]?["file"] ?? "内置")
        }
        return names.indices.contains(row) ? names[row] : nil
    }
    func tableViewSelectionDidChange(_ notification: Notification) {
        if notification.object as? NSTableView === styles {
            showPreview()
            return
        }
        remove.isEnabled = names.indices.contains(table.selectedRow)
    }
    @objc func removeCell() {
        guard names.indices.contains(table.selectedRow) else { return }
        let name = names[table.selectedRow]
        guard alert("移除“\(name)”？", confirm: true) else { return }
        updateCell(MinusRemoveCell, name)
    }
    @objc func importCell() { if let url = localResource(dict: true) { updateCell(MinusImportCell, url.path) } }
    private func updateCell(_ op: Int, _ name: String) {
        cellInfo.stringValue = "正在更新词库…"
        engine.update(op, name: name) { [weak self] error in if let error { self?.cellInfo.stringValue = error } }
    }
    private func addBases() {
        let page = SettingsPage("基础码表", owner: self)
        page.group(engine.wubi ? "五笔码表" : "拼音词库", 8, 7, 302, 144)
        baseChoice.frame = page.rect(15, 23, 288, 118)
        let rows = engine.wubi ? 5 : 3
        let columns = engine.wubi ? 3 : 2
        let width = baseChoice.bounds.width / CGFloat(columns)
        let height = baseChoice.bounds.height / CGFloat(rows)
        for (position, base) in engine.bases.enumerated() {
            let x = CGFloat(position / rows) * width + 12
            let y = baseChoice.bounds.height - (CGFloat(position % rows) + 0.5) * height - 11
            baseChoice.add(base.title, Int(base.index), NSRect(x: x, y: y, width: width - 16, height: 22))
        }
        initialBase = minusSource(engine.ptr)
        baseChoice.integerValue = Int(initialBase)
        baseChoice.setAccessibilityElement(true)
        baseChoice.setAccessibilityRole(.radioGroup)
        baseChoice.setAccessibilityLabel("基础码表")
        baseChoice.setAccessibilityChildren(baseChoice.buttons)
        page.addSubview(baseChoice)
        page.text("点击「确定」切换基础码表。已导入的细胞词库会与新码表重新合并。", 12, 159, 294, 28)
    }

    @objc func openSkins() { selectPage("皮肤") }
    func addSkins(_ page: SettingsPage) {
        let compact = engine.wubi
        if !compact { page.text("已安装的皮肤", 8, 7, 167, 12) }
        let scroll = NSScrollView(frame: compact ? page.rect(15, 81, 167, 101) : page.rect(8, 22, 164, 139))
        for (key, title) in [("name", "名称"), ("file", "文件")] {
            let column = NSTableColumn(identifier: NSUserInterfaceItemIdentifier(key))
            column.title = title
            column.width = (scroll.frame.width - 24) / 2
            styles.addTableColumn(column)
        }
        styles.delegate = self
        styles.dataSource = self
        styles.usesAlternatingRowBackgroundColors = true
        styles.allowsEmptySelection = false
        scroll.borderType = .bezelBorder
        scroll.documentView = styles
        scroll.hasVerticalScroller = true
        page.addSubview(scroll)
        preview.imageScaling = .scaleProportionallyDown
        author.alignment = .center
        author.font = .systemFont(ofSize: 12)
        if compact {
            page.place(preview, 191, 85, 111, 36)
            page.place(author, 191, 124, 111, 18)
            page.button("导入皮肤…", 205, 145, 83, #selector(importSkin))
            page.text("导入后立即应用", 191, 168, 111, 13, true)
        } else {
            page.group("预览", 179, 17, 131, 144)
            page.place(preview, 186, 32, 117, 87)
            page.place(author, 186, 121, 117, 34)
            page.button("导入皮肤…", 8, 168, 76, #selector(importSkin))
            page.text("选择后点「确定」应用。导入后立即应用。", 91, 168, 218, 16)
        }
        reloadSkins()
    }
    @objc func reloadSkins() {
        skins = [Skin(folder: nil)] + Skin.installed(engine.root)
        initialSkin = Skin.current.folder
        styles.reloadData()
        let index = skins.firstIndex { $0.folder?.lastPathComponent == initialSkin?.lastPathComponent } ?? 0
        styles.selectRowIndexes(IndexSet(integer: index), byExtendingSelection: false)
        styles.scrollRowToVisible(index)
        showPreview()
    }
    @objc func showPreview() {
        guard skins.indices.contains(styles.selectedRow) else { return }
        let skin = skins[styles.selectedRow]
        let name = skin.sections["skin"]?["author"] ?? ""
        var label = name.isEmpty ? "" : "制作人 " + name
        if !skin.missingFonts.isEmpty { label += "\n缺少字体 " + skin.missingFonts.joined(separator: "、") }
        author.stringValue = label
        author.toolTip = label
        preview.image = skin.preview()
    }
    @objc func importSkin() {
        if let url = localResource(dict: false) {
            Skin.install(url, root: engine.root) { error in if let error { _ = alert(error) } }
        }
    }
}

func editTable(_ engine: Engine, action: Int, list: Int32) {
    var path = ""
    if action == MinusImport || action == MinusExport {
        let dialog: NSSavePanel = action == MinusImport ? NSOpenPanel() : NSSavePanel()
        dialog.allowedContentTypes = [.plainText]
        guard dialog.runModal() == .OK, let url = dialog.url else { return }
        if action == MinusImport && list != 0 && !alert("替换当前自定义表？", confirm: true) { return }
        path = url.path
    } else {
        let message = action == MinusRestore ? "恢复原表词条和符号？" : "删除导入内容并隐藏原表对应内容？导入内容无法恢复，请先导出备份。"
        guard alert(message, confirm: true) else { return }
    }
    if minusEditWubi(engine.ptr, Int32(action), list, path) {
        if action != MinusExport { engine.reload() }
    } else {
        _ = alert("操作失败。请检查 UTF-8 格式和文件权限。导出需使用新文件，码表更改后请重试。")
    }
}
extension InputSession {
    func buildMenu(controller: MinusInputController? = nil) -> NSMenu {
        let menu = NSMenu()
        guard let e = engine else { return menu }
        let action = controller == nil ? #selector(command(_:)) : #selector(MinusInputController.menuCommand(_:))
        func item(_ title: String, _ id: String, _ target: NSMenu, _ checked: Bool = false) {
            let entry = target.addItem(withTitle: title, action: action, keyEquivalent: "")
            if let controller { entry.target = controller } else { entry.target = self }
            entry.tag = target.numberOfItems
            entry.representedObject = id
            entry.state = checked ? .on : .off
        }
        func group(_ title: String) -> NSMenu {
            let entry = menu.addItem(withTitle: title, action: nil, keyEquivalent: "")
            let child = NSMenu(title: title)
            entry.submenu = child
            return child
        }
        if installedModes.count > 1 {
            item("拼音减减", "pinyin", menu, !e.wubi)
            item("五笔减减", "wubi", menu, e.wubi)
            menu.addItem(.separator())
        }
        item("隔离模式", "isolate", menu, isolated)
        item("中文输入", "language", menu, e.state.chinese)
        item("全角字符", "width", menu, e.state.fullWidth)
        item("中文标点", "punctuation", menu, e.state.punctuation)
        item("候选窗口横版", "horizontal", menu, e.horizontal)
        item("候选窗口竖版", "vertical", menu, !e.horizontal)
        menu.addItem(.separator())
        if isolated { return menu }
        // IMK can report the first child for every submenu selection. Keep
        // submenus local to the status panel and open settings from the system menu.
        if controller != nil {
            item("基础码表…", "chooseBase", menu)
        } else {
            let base = group("基础码表")
            let selected = minusSource(e.ptr)
            for source in e.bases {
                item(source.title, "base\(source.index)", base, source.index == selected)
            }
        }
        item("加载细胞词库…", "dict", menu)
        item("词库管理…", "cells", menu)
        if controller != nil {
            if e.wubi { item("五笔码表管理…", "stats", menu) }
            item("加载皮肤…", "skin", menu)
            item("皮肤…", "styles", menu)
            for name in Skin.current.missingFonts { item("补全字体「" + name + "」…", "font" + name, menu) }
            item("设置…", "settings", menu)
            return menu
        }
        if let cells = e.cells(), !cells.isEmpty {
            let list = group("移除细胞词库")
            for name in cells { item(name, "cell" + name, list) }
        }
        if e.wubi {
            let table = group("五笔码表管理")
            item("码表统计…", "stats", table)
            for (i, title) in ["词条和符号", "三重简码", "常用字表"].enumerated() {
                item("导入" + title + "…", "import\(i)", table)
                item("导出" + title + "…", "export\(i)", table)
            }
            item("删除词条…", "delete0", table)
            item("删除符号…", "delete1", table)
            item("恢复原表词条和符号…", "restore", table)
        }
        let skins = group("皮肤")
        item("加载皮肤…", "skin", skins)
        item("皮肤管理…", "styles", skins)
        item("默认皮肤", "default", skins, Skin.current.folder == nil)
        for skin in Skin.installed(e.root) {
            guard let folder = skin.folder else { continue }
            if !skin.sections.isEmpty {
                item(
                    skin.name, "use" + folder.lastPathComponent, skins,
                    folder.lastPathComponent == Skin.current.folder?.lastPathComponent)
                if let preview = skin.image("horizontal", section: "horizontal", time: 0)
                    ?? skin.image("status", section: "status", time: 0)
                {
                    let scale = min(72 / preview.size.width, 30 / preview.size.height)
                    preview.size = NSSize(width: preview.size.width * scale, height: preview.size.height * scale)
                    skins.items.last?.image = preview
                }
            }
        }
        let missing = Skin.current.missingFonts
        if !missing.isEmpty {
            let fonts = group("补全皮肤字体")
            for name in missing { item(name, "font" + name, fonts) }
        }
        item("设置…", "settings", menu)
        return menu
    }
    func showPreferences(_ section: String? = nil) {
        guard !isolated, let e = engine else { return }
        if preferences?.engine !== e || preferences?.window?.isVisible != true { preferences = Preferences(e) }
        NSApp.activate()
        preferences?.showWindow(nil)
        if let section { preferences?.selectPage(section) }
        preferences?.window?.orderFrontRegardless()
    }
    func openResources(dict: Bool) {
        guard !isolated, let e = engine else { return }
        Resources.launch(e, dict: dict)
    }
    @objc func command(_ entry: NSMenuItem) {
        guard let id = entry.representedObject as? String, let e = engine else { return }
        let p = e.ptr

        switch id {
        case "pinyin", "wubi":
            change(id == "wubi")
            target?.selectMode(modeID)
        case "isolate": isolate(!isolated)
        case "language": action(MinusLanguage)
        case "width": action(MinusWidth)
        case "punctuation": action(MinusPunctuation)
        case "horizontal", "vertical":
            let key = e.wubi ? "layout" : "horizontal"
            let value = e.wubi ? (id == "vertical" ? 2 : min(1, e.option("layout"))) : (id == "horizontal" ? 1 : 0)
            minusOption(p, key, Int32(value))
            if e.root == support {
                var all = imeDefaults.dictionary(forKey: e.defaultsKey) ?? [:]
                all[key] = value
                imeDefaults.set(all, forKey: e.defaultsKey)
            }
        case "chooseBase": showPreferences("基础码表")
        case "settings": showPreferences()
        case "cells": showPreferences("词库管理")
        case "styles": showPreferences("皮肤")
        case "stats": showPreferences("第一码表")
        case "dict", "skin": openResources(dict: id == "dict")
        case "default":
            Skin.activate(Skin(folder: nil), persist: e.root == support)
        case "restore": editTable(e, action: MinusRestore, list: 0)
        default:
            let list = Int32(id.suffix(1)) ?? 0
            if id.hasPrefix("font") {
                if let raw = minusFontSource(String(id.dropFirst(4))), let url = URL(string: String(cString: raw)) {
                    NSWorkspace.shared.open(url)
                } else {
                    NSWorkspace.shared.open(URL(fileURLWithPath: "/System/Applications/Font Book.app"))
                }
            }
            if id.hasPrefix("base"), let i = Int32(id.dropFirst(4)) {
                e.selectBase(i)
            }
            if id.hasPrefix("cell") && alert("移除“\(id.dropFirst(4))”？", confirm: true) {
                e.update(MinusRemoveCell, name: String(id.dropFirst(4))) { error in if let error { _ = alert(error) } }
            }
            if id.hasPrefix("use") {
                let folder = e.root.appendingPathComponent("skins").appendingPathComponent(String(id.dropFirst(3)))
                Skin.activate(Skin(folder: folder), persist: e.root == support)
            }
            if id.hasPrefix("delete") { editTable(e, action: MinusDelete, list: list) }
            if id.hasPrefix("import") || id.hasPrefix("export") {
                editTable(e, action: id.hasPrefix("import") ? MinusImport : MinusExport, list: list)
            }
        }
        display()
    }
}
