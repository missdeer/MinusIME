// Build-time artwork for the InputMethodKit menu. The status panel uses its own color PNGs.
import AppKit
import CoreText

let folder = URL(fileURLWithPath: CommandLine.arguments[1])
for (name, symbol) in [("pinyin", "拼"), ("wubi", "五")] {
    let url = folder.appendingPathComponent(name + "-menu.pdf")
    var page = CGRect(x: 0, y: 0, width: 22, height: 16)
    let font = CTFontCreateForString(
        NSFont.systemFont(ofSize: 13, weight: .bold),
        symbol as CFString, CFRange(location: 0, length: 1))
    var unit = symbol.utf16.first!
    var glyph: CGGlyph = 0
    guard CTFontGetGlyphsForCharacters(font, &unit, &glyph, 1),
        let path = CTFontCreatePathForGlyph(font, glyph, nil),
        let pdf = CGContext(url as CFURL, mediaBox: &page, nil)
    else {
        fatalError("无法生成输入源图标 \(name)")
    }
    pdf.beginPDFPage(nil)
    pdf.setFillColor(gray: 0, alpha: 1)
    pdf.addPath(CGPath(roundedRect: page, cornerWidth: 3.5, cornerHeight: 3.5, transform: nil))
    let bounds = path.boundingBoxOfPath
    var offset = CGAffineTransform(translationX: page.midX - bounds.midX, y: page.midY - bounds.midY)
    pdf.addPath(path.normalized(using: .winding).copy(using: &offset)!)
    pdf.fillPath(using: .evenOdd)
    pdf.endPDFPage()
    pdf.closePDF()
}
