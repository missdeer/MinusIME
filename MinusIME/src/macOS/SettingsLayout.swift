import AppKit

// Each radio group has its own superview so AppKit's automatic grouping cannot
// deselect a button in a neighbouring group. Tags are the stored option values.
final class RadioChoice: NSControl {
    private(set) var buttons = [NSButton]()
    weak var owner: Preferences?
    override var integerValue: Int {
        get { buttons.first { $0.state == .on }?.tag ?? 0 }
        set { for b in buttons { b.state = b.tag == newValue ? .on : .off } }
    }
    override var isEnabled: Bool {
        get { buttons.contains { $0.isEnabled } }
        set { for b in buttons { b.isEnabled = newValue } }
    }
    func add(_ title: String, _ tag: Int, _ frame: NSRect) {
        let button = NSButton(radioButtonWithTitle: title, target: self, action: #selector(selectValue(_:)))
        button.frame = frame
        button.tag = tag
        buttons.append(button)
        addSubview(button)
    }
    @objc private func selectValue(_ sender: NSButton) {
        integerValue = sender.tag
        owner?.refresh(self)
    }
}

final class NumberChoice: NSControl, NSTextFieldDelegate {
    private let field = NSTextField()
    private let stepper = NSStepper()
    private let limits: ClosedRange<Int>
    init(_ bounds: NSRect, limits: ClosedRange<Int>) {
        self.limits = limits
        super.init(frame: bounds)
        field.frame = NSRect(x: 0, y: 1, width: bounds.width - 22, height: 23)
        field.alignment = .right
        field.delegate = self
        field.target = self
        field.action = #selector(change(_:))
        addSubview(field)
        stepper.minValue = Double(limits.lowerBound)
        stepper.maxValue = Double(limits.upperBound)
        stepper.valueWraps = false
        stepper.frame = NSRect(x: bounds.width - 20, y: 0, width: 20, height: 26)
        stepper.target = self
        stepper.action = #selector(change(_:))
        addSubview(stepper)
    }
    required init?(coder: NSCoder) { fatalError() }
    override var integerValue: Int {
        get { min(limits.upperBound, max(limits.lowerBound, field.integerValue)) }
        set {
            let value = min(limits.upperBound, max(limits.lowerBound, newValue))
            field.integerValue = value
            stepper.integerValue = value
        }
    }
    override var isEnabled: Bool {
        get { field.isEnabled }
        set {
            field.isEnabled = newValue
            stepper.isEnabled = newValue
        }
    }
    @objc private func change(_ sender: NSControl) { integerValue = sender.integerValue }
    func controlTextDidEndEditing(_ notification: Notification) { integerValue = field.integerValue }
}

// Keep the 318 x 198 dialog units used by win32/settings.rc, with native AppKit
// font metrics, focus handling and field heights. Only lists need scrolling.
final class SettingsPage: NSView {
    unowned let owner: Preferences
    init(_ title: String, owner: Preferences) {
        self.owner = owner
        let tab = NSTabViewItem(identifier: title)
        tab.label = title
        super.init(frame: NSRect(origin: .zero, size: owner.tabs.contentRect.size))
        tab.view = self
        owner.tabs.addTabViewItem(tab)
    }
    required init?(coder: NSCoder) { fatalError() }
    func rect(_ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) -> NSRect {
        NSRect(
            x: x * bounds.width / 318, y: (198 - y - h) * bounds.height / 198, width: w * bounds.width / 318,
            height: h * bounds.height / 198
        ).integral
    }
    func place(_ view: NSView, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) {
        view.frame = rect(x, y, w, h)
        addSubview(view)
    }
    func group(_ title: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat) {
        let box = NSBox(frame: rect(x, y, w, h))
        box.title = title
        box.titleFont = .systemFont(ofSize: 13, weight: .medium)
        box.titlePosition = .atTop
        addSubview(box)
    }
    func text(_ title: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ h: CGFloat, _ center: Bool = false) {
        let label = NSTextField(wrappingLabelWithString: title)
        if center { label.alignment = .center }
        let box = rect(x, y, w, h)
        let height = min(box.height, ceil(label.sizeThatFits(box.size).height))
        label.frame = NSRect(
            x: box.minX, y: box.maxY - height - (h <= 16 ? floor((box.height - height) / 2) : 0), width: box.width,
            height: height)
        addSubview(label)
    }
    private func option(_ key: String) -> Option {
        guard let option = owner.engine.options.first(where: { $0.key == key }) else {
            preconditionFailure("Unknown preference \(key)")
        }
        return option
    }
    private func bind(_ key: String, _ control: NSControl) {
        control.identifier = NSUserInterfaceItemIdentifier(key)
        owner.controls[key] = control
        let value = owner.engine.option(key)
        if let popup = control as? NSPopUpButton {
            popup.selectItem(at: value)
        } else if let button = control as? NSButton {
            button.integerValue = owner.inverted(key) ? 1 - value : value
        } else {
            control.integerValue = value
        }
        addSubview(control)
    }
    func check(_ key: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat) {
        let title = option(key).title
        let control = NSButton(checkboxWithTitle: title, target: owner, action: #selector(Preferences.refresh(_:)))
        control.frame = rect(x, y, w, 12)
        bind(key, control)
    }
    func radio(_ key: String, _ positions: [(Int, CGFloat, CGFloat, CGFloat)]) {
        let labels = option(key).choices
        let boxes = positions.map { rect($0.1, $0.2, $0.3, 12) }
        let area = boxes.reduce(NSRect.null) { $0.union($1) }
        let control = RadioChoice(frame: area)
        control.owner = owner
        for (position, box) in zip(positions, boxes) {
            control.add(labels[position.0], position.0, box.offsetBy(dx: -area.minX, dy: -area.minY))
        }
        bind(key, control)
    }
    func combo(_ key: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat) {
        let menu = NSPopUpButton(frame: rect(x, y, w, 15))
        menu.addItems(withTitles: option(key).choices)
        bind(key, menu)
    }
    func number(_ key: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat) {
        let box = rect(x, y, w, 15)
        let frame = NSRect(x: box.minX, y: floor(box.midY) - 13, width: box.width, height: 26)
        let field = NumberChoice(frame, limits: option(key).range!)
        field.setAccessibilityLabel(option(key).title)
        bind(key, field)
    }
    @discardableResult
    func button(_ title: String, _ x: CGFloat, _ y: CGFloat, _ w: CGFloat, _ action: Selector) -> NSButton {
        let button = NSButton(title: title, target: owner, action: action)
        place(button, x, y, w, 16)
        return button
    }
}

extension Preferences {
    func wubiPages() {
        addSettingsPage()
        addWubiKeysPage()
        addWubiUiPage()
        addWubiTablePage()
    }
    private func addSettingsPage() {
        let page = SettingsPage("系统设置", owner: self)
        page.group("单字检索范围", 7, 4, 304, 32)
        page.group("其它检索选项", 7, 41, 149, 71)
        page.check("phrases", 16, 54, 65)
        page.check("symbols", 85, 54, 63)
        page.check("fullPhrases", 16, 68, 130)
        page.check("noUserDictionary", 16, 82, 130)
        page.check("wanxiangExtension", 16, 96, 130)
        page.group("候选提示", 7, 117, 149, 74)
        page.check("incomplete", 16, 131, 65)
        page.check("codeHints", 85, 131, 63)
        page.check("highlightShort", 16, 149, 130)
        page.check("demoteShort", 16, 167, 130)
        page.group("杂项", 162, 41, 149, 150)
        page.check("triple", 171, 54, 134)
        page.check("moveOne", 171, 70, 134)
        page.check("fourCodeFrequency", 171, 86, 134)
        page.check("customFirst", 171, 102, 134)
        page.check("collisionSound", 171, 124, 87)
        page.check("muteErrors", 171, 141, 87)
        page.check("wave", 260, 132, 45)
        page.text("Ctrl + 数字键可手动调频", 171, 167, 133, 16)
        page.radio("charset", [(0, 15, 17, 40), (1, 60, 17, 51), (2, 117, 17, 62), (3, 184, 17, 54), (4, 243, 17, 61)])
    }
    private func addWubiKeysPage() {
        let page = SettingsPage("键盘设置", owner: self)
        page.group("2、3 重码选择", 7, 4, 139, 69)
        page.check("punctuationSelection", 16, 17, 120)
        page.check("commaSelection", 16, 35, 120)
        page.check("noShiftSelection", 16, 53, 120)
        page.group("翻页键", 152, 4, 159, 69)
        page.check("commaPeriod", 161, 15, 140)
        page.check("brackets", 161, 29, 140)
        page.check("tabPages", 161, 43, 140)
        page.check("minusEquals", 161, 57, 140)
        page.group("其它键盘设置", 7, 78, 304, 113)
        page.text("中英文切换键", 16, 94, 66, 12)
        page.combo("switchKey", 84, 91, 90)
        page.check("noDigitSelection", 16, 111, 283)
        page.check("chineseNumbers", 16, 126, 283)
        page.check("enterCode", 16, 141, 283)
        page.check("quickEnglish", 16, 156, 283)
        page.check("capitalEnglish", 16, 171, 283)
    }
    private func addWubiUiPage() {
        let page = SettingsPage("界面设置", owner: self)
        page.group("窗口定位方式", 7, 4, 110, 60)
        page.check("followCaret", 15, 23, 99)
        page.group("候选窗类型", 123, 4, 188, 60)
        page.text("项数", 132, 41, 25, 12)
        page.number("candidatesPerPage", 159, 38, 37)
        page.text("字体大小", 207, 41, 48, 12)
        page.combo("fontSize", 255, 38, 45)
        page.group("界面风格", 7, 69, 304, 122)
        page.radio("layout", [(0, 132, 18, 49), (1, 189, 18, 49), (2, 246, 18, 49)])
        addSkins(page)
    }
    private func addWubiTablePage() {
        let page = SettingsPage("第一码表", owner: self)
        page.group("词条管理", 7, 4, 194, 115)
        page.text("删除前请导出备份，操作立即生效。", 12, 43, 183, 12, true)
        page.group("重码字词排序", 207, 27, 104, 92)
        page.group("码表信息（五笔）", 7, 124, 304, 67)
        page.radio("order", [(1, 216, 42, 90), (2, 216, 61, 90), (3, 216, 80, 90), (0, 216, 99, 90)])
        addManagement(page)
    }
    func pinyinPages() {
        addGeneralPage()
        addFuzzyPage()
        addKeysPage()
        addDisplayPage()
        addHabitsPage()
        addAuxPage()
        addOtherPage()
    }
    private func addGeneralPage() {
        let page = SettingsPage("常规", owner: self)
        page.group("简拼方式", 8, 5, 146, 60)
        page.text("卷舌音简拼可保留完整声母，也可以只输入首字母。", 16, 18, 129, 25)
        page.group("字词频度调整方式", 8, 70, 146, 43)
        page.group("用户词库大小限制", 8, 118, 146, 43)
        page.text("检索字符集", 12, 175, 58, 12)
        page.combo("charset", 76, 172, 74)
        page.group("其他", 161, 5, 149, 94)
        page.check("chinesePunctuation", 174, 19, 120)
        page.check("fullWidth", 174, 34, 120)
        page.check("chineseNumbers", 174, 49, 120)
        page.check("arabicFirst", 185, 64, 120)
        page.check("initialEnglish", 174, 79, 120)
        page.group("智能功能", 161, 104, 149, 86)
        page.check("compose", 174, 116, 128)
        page.check("forgetSentences", 174, 130, 128)
        page.check("phraseFrequency", 174, 144, 128)
        page.check("singleFrequency", 174, 158, 128)
        page.check("noUserDictionary", 174, 172, 128)
        page.radio("shortInitials", [(0, 20, 46, 65), (1, 85, 46, 65)])
        page.radio("frequency", [(0, 16, 88, 45), (1, 61, 88, 45), (2, 106, 88, 45)])
        page.radio("dictionarySize", [(0, 16, 136, 45), (1, 61, 136, 45), (2, 106, 136, 45)])
    }
    private func addFuzzyPage() {
        let page = SettingsPage("模糊音", owner: self)
        page.group("声母", 9, 9, 78, 168)
        page.group("韵母", 97, 9, 87, 168)
        page.check("fuzzy[0]", 21, 27, 60)
        page.check("fuzzy[1]", 21, 51, 60)
        page.check("fuzzy[2]", 21, 75, 60)
        page.check("fuzzy[3]", 21, 99, 60)
        page.check("fuzzy[4]", 21, 123, 60)
        page.check("fuzzy[5]", 21, 147, 60)
        page.check("fuzzy[6]", 108, 27, 68)
        page.check("fuzzy[7]", 108, 51, 68)
        page.check("fuzzy[8]", 108, 75, 68)
        page.check("fuzzy[9]", 108, 99, 68)
        page.check("fuzzy[10]", 108, 123, 68)
        page.text("示例说明", 198, 16, 100, 12)
        page.text("“泥”通常输入 ni。勾选 n = l 后，输入 li 也能找到“泥”。词组输入也可以使用模糊音。", 198, 33, 106, 95)
    }
    private func addKeysPage() {
        let page = SettingsPage("重码键", owner: self)
        page.group("二三候选", 7, 4, 142, 106)
        page.text("用左右功能键分别选择第二、第三候选。", 16, 17, 125, 26)
        page.group("翻页键", 7, 115, 142, 74)
        page.text("Tab 下一页，Shift+Tab 上一页。", 15, 130, 127, 24)
        page.check("minusEquals", 15, 166, 40)
        page.check("brackets", 58, 166, 40)
        page.check("commaPeriod", 101, 166, 40)
        page.group("切换中英文快捷键", 155, 4, 156, 52)
        page.check("commitOnSwitch", 162, 36, 145)
        page.group("数字键", 155, 60, 156, 51)
        page.check("noDigitSelection", 162, 74, 141)
        page.check("strokeDigits", 162, 92, 141)
        page.group("每页重码最多显示个数", 155, 115, 156, 74)
        page.text("首页", 171, 135, 58, 12)
        page.number("candidatesPerPage", 229, 133, 34)
        page.text("其他页", 171, 160, 58, 12)
        page.number("otherPage", 229, 158, 34)
        page.radio("selectionKey", [(0, 15, 43, 130), (1, 15, 58, 130), (2, 15, 73, 130), (3, 15, 88, 130)])
        page.radio("switchKey", [(0, 162, 18, 48), (1, 210, 18, 48), (2, 258, 18, 48)])
    }
    private func addDisplayPage() {
        let page = SettingsPage("重码显示", owner: self)
        page.group("词组重码显示最多页数", 8, 8, 144, 170)
        page.text("限制词组的显示页数，可以方便快速地找到单字。", 18, 26, 123, 36)
        page.check("limitPages", 18, 69, 125)
        page.text("最多页数", 18, 93, 64, 12)
        page.number("phrasePages", 82, 91, 34)
        page.group("其他", 159, 8, 151, 170)
        page.check("pinWords", 170, 30, 129)
        page.check("symbols", 170, 53, 129)
        page.check("symbolGroups", 170, 76, 129)
        page.text("例如，输入 jh 可选择句号，输入 osz 可选择带圈数字。", 170, 111, 124, 51)
    }
    private func addHabitsPage() {
        let page = SettingsPage("打字习惯", owner: self)
        page.group("数字后面自动跟英文标点", 6, 3, 135, 61)
        page.group("长词联想", 6, 68, 135, 124)
        page.text("开始联想音节数", 14, 105, 81, 12)
        page.number("longStart", 95, 103, 34)
        page.text("长词起始显示位置", 14, 127, 81, 12)
        page.number("longPosition", 95, 125, 34)
        page.text("长词显示个数", 14, 149, 81, 12)
        page.number("longCount", 95, 147, 34)
        page.text("0 表示不限制个数", 14, 168, 116, 12)
        page.check("separate", 153, 4, 161)
        page.check("pushPunctuation", 153, 18, 161)
        page.check("pageAux", 153, 32, 161)
        page.check("selectAux", 153, 46, 161)
        page.check("zeroAux", 153, 60, 161)
        page.check("tabSingle", 153, 74, 161)
        page.check("vEnglish", 153, 88, 161)
        page.check("vSpaces", 153, 102, 161)
        page.check("incomplete", 153, 116, 161)
        page.check("autoSplit", 153, 130, 161)
        page.check("repeatSymbols", 153, 144, 161)
        page.check("undoWord", 153, 158, 161)
        page.check("punctuationSelection", 153, 172, 161)
        page.radio("afterNumber", [(0, 18, 15, 110), (1, 18, 30, 110), (2, 18, 45, 110)])
        page.radio("longMode", [(0, 10, 82, 43), (1, 53, 82, 43), (2, 96, 82, 43)])
    }
    private func addAuxPage() {
        let page = SettingsPage("辅助码", owner: self)
        page.group("常规设置", 8, 6, 302, 94)
        page.text("输入拼音后按 Tab 进入辅助码模式。输入偏旁拼音首字母，或用 h、s、p、d（n）、z 依次输入横、竖、撇、点（捺）、折。", 19, 22, 276, 38)
        page.check("noStrokes", 24, 61, 130)
        page.check("auxSingle", 24, 79, 130)
        page.check("customAux", 19, 110, 179)
        page.text("用自定义偏旁码替换内置偏旁码。请将 UTF-8 文本放入辅助码目录，每行一个汉字，后接以空格分隔的辅助码。", 19, 128, 280, 40)
        addAuxiliary(page)
    }
    private func addOtherPage() {
        let page = SettingsPage("其他", owner: self)
        page.group("输入板窗口", 9, 8, 144, 168)
        page.check("followCaret", 24, 25, 123)
        page.check("topmost", 24, 48, 123)
        page.check("hideMarker", 24, 71, 123)
        page.check("hideTips", 24, 94, 123)
        page.check("horizontal", 24, 117, 123)
        page.check("keepFocus", 24, 140, 123)
        page.group("提示", 163, 8, 145, 66)
        page.check("muteErrors", 176, 30, 121)
        page.text("焦点保留开启时，返回输入窗口后沿用之前的中英文、全半角和标点状态。", 171, 96, 127, 77)
        page.button("皮肤管理…", 171, 151, 110, #selector(openSkins))
    }
}
