import AppKit
import CoreText
import Metal

private typealias Vector = SIMD4<Float>

private func pixels(_ rect: CGRect) -> Vector {
    Vector(Float(rect.minX), Float(rect.minY), Float(rect.width), Float(rect.height))
}

private func tint(_ color: NSColor) -> Vector {
    let c = color.usingColorSpace(.sRGB) ?? .black
    return Vector(Float(c.redComponent), Float(c.greenComponent), Float(c.blueComponent), 1) * Float(c.alphaComponent)
}

// Matches Quad in Panels.metal. Consecutive quads sharing a texture form one instanced draw.
private struct Quad {
    let rect, source, tint, options: Vector
}

private struct GlyphKey: Hashable {
    let font: NSFont
    let glyph: CGGlyph
    let scale: CGFloat
    let smooth: Bool
}

private struct Glyph {
    let source: CGRect
    let offset: CGPoint
}

// Append only. When the page fills, earlier draws retain the old texture until the GPU is done.
private final class GlyphPage {
    static let side = 1024
    let texture: MTLTexture
    var entries = [GlyphKey: Glyph]()
    var x = 0, y = 0, rowHeight = 0
    init?(_ device: MTLDevice) {
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .bgra8Unorm, width: Self.side, height: Self.side, mipmapped: false)
        descriptor.storageMode = .private
        guard let texture = device.makeTexture(descriptor: descriptor) else { return nil }
        self.texture = texture
    }
    func reserve(_ w: Int, _ h: Int) -> MTLOrigin? {
        if x + w > Self.side {
            x = 0
            y += rowHeight
            rowHeight = 0
        }
        guard y + h <= Self.side else { return nil }
        defer {
            x += w
            rowHeight = max(rowHeight, h)
        }
        return MTLOrigin(x: x, y: y, z: 0)
    }
}

private func bitmap(_ width: Int, _ height: Int, data: UnsafeMutableRawPointer? = nil, stride: Int = 0) -> CGContext? {
    CGContext(
        data: data, width: width, height: height, bitsPerComponent: 8, bytesPerRow: stride,
        space: CGColorSpace(name: CGColorSpace.sRGB)!,
        bitmapInfo: CGBitmapInfo.byteOrder32Little.rawValue | CGImageAlphaInfo.premultipliedFirst.rawValue)
}

// Both panels draw on the main thread and submit to the same queue. Atlas uploads
// and reads are ordered on that queue without waiting for an earlier frame on the CPU.
final class PanelRenderer {
    let queue: MTLCommandQueue
    fileprivate let blend, replace: MTLRenderPipelineState
    fileprivate var page: GlyphPage?
    private let pictures = NSCache<NSImage, MTLTexture>()
    private let symbols = NSCache<NSString, MTLTexture>()

    init?(_ device: MTLDevice) {
        guard let queue = device.makeCommandQueue(),
            let url = Bundle.main.url(forResource: "Panels", withExtension: "metal")
        else { return nil }
        self.queue = queue
        do {
            let library = try device.makeLibrary(source: String(contentsOf: url, encoding: .utf8), options: nil)
            let descriptor = MTLRenderPipelineDescriptor()
            descriptor.vertexFunction = library.makeFunction(name: "panelVertex")
            descriptor.fragmentFunction = library.makeFunction(name: "panelFragment")
            let color = descriptor.colorAttachments[0]!
            color.pixelFormat = .bgra8Unorm
            replace = try device.makeRenderPipelineState(descriptor: descriptor)
            color.isBlendingEnabled = true
            color.sourceRGBBlendFactor = .one
            color.sourceAlphaBlendFactor = .one
            color.destinationRGBBlendFactor = .oneMinusSourceAlpha
            color.destinationAlphaBlendFactor = .oneMinusSourceAlpha
            blend = try device.makeRenderPipelineState(descriptor: descriptor)
        } catch {
            NSLog("MinusIME Metal pipeline: %@", error.localizedDescription)
            return nil
        }
        pictures.totalCostLimit = 48 * 1024 * 1024
        symbols.countLimit = 48
    }

    private func upload(_ context: CGContext) -> MTLTexture? {
        let w = context.width
        let h = context.height
        let descriptor = MTLTextureDescriptor.texture2DDescriptor(
            pixelFormat: .bgra8Unorm, width: w, height: h, mipmapped: false)
        guard let bytes = context.data, let texture = queue.device.makeTexture(descriptor: descriptor) else {
            return nil
        }
        texture.replace(
            region: MTLRegionMake2D(0, 0, w, h), mipmapLevel: 0, withBytes: bytes,
            bytesPerRow: context.bytesPerRow)
        return texture
    }

    fileprivate func texture(_ image: NSImage) -> MTLTexture? {
        if let cached = pictures.object(forKey: image) { return cached }
        guard let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil),
            let context = bitmap(cg.width, cg.height)
        else { return nil }
        context.draw(cg, in: CGRect(x: 0, y: 0, width: cg.width, height: cg.height))
        guard let texture = upload(context) else { return nil }
        pictures.setObject(texture, forKey: image, cost: cg.width * cg.height * 4)
        return texture
    }

    // The four built-in vector icons are independent of the skin and hover background.
    fileprivate func symbol(_ index: Int, _ on: Bool, _ scale: CGFloat) -> MTLTexture? {
        let size = Int(ceil(16 * scale))
        let key = "\(index)-\(on)-\(size)" as NSString
        if let cached = symbols.object(forKey: key) { return cached }
        guard let context = bitmap(size, size) else { return nil }
        context.translateBy(x: 0, y: CGFloat(size))
        context.scaleBy(x: scale, y: -scale)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: true)
        drawStatusButton(index, on, NSRect(x: 0, y: 0, width: 16, height: 16), hot: false, pressed: false)
        NSGraphicsContext.restoreGraphicsState()
        guard let texture = upload(context) else { return nil }
        symbols.setObject(texture, forKey: key)
        return texture
    }
}

final class PanelPass {
    private struct Batch {
        let texture: MTLTexture?
        let copy: Bool
        let start: Int
    }
    private let renderer: PanelRenderer
    private let buffer: MTLCommandBuffer
    private var upload: MTLBlitCommandEncoder?
    private var staging: MTLBuffer?
    private var stagingOffset = 0
    private var quads = [Quad]()
    private var batches = [Batch]()
    private(set) var scale: CGFloat
    private var origin = CGPoint.zero
    private var nearest = false
    private var failed = false

    init(_ renderer: PanelRenderer, buffer: MTLCommandBuffer, scale: CGFloat) {
        self.renderer = renderer
        self.buffer = buffer
        self.scale = scale
    }

    func useBitmapUnits(_ unit: CGFloat) {
        scale *= unit
        nearest = true
    }

    func translateY(_ y: CGFloat) { origin.y += y * scale }

    private func deviceRect(_ box: CGRect) -> CGRect {
        CGRect(
            x: box.minX * scale + origin.x, y: box.minY * scale + origin.y,
            width: box.width * scale, height: box.height * scale)
    }

    private func append(_ quad: Quad, _ texture: MTLTexture?, copy: Bool = false) {
        if batches.isEmpty || batches.last?.texture !== texture || batches.last?.copy != copy {
            batches.append(Batch(texture: texture, copy: copy, start: quads.count))
        }
        quads.append(quad)
    }

    func fill(_ box: CGRect, _ color: NSColor, radius: CGFloat = 0, border: CGFloat = 0) {
        guard !box.isEmpty else { return }
        append(
            Quad(
                rect: pixels(deviceRect(box)), source: .zero, tint: tint(color),
                options: Vector(1, 1, Float(radius * scale), Float(border * scale))), nil)
    }

    func image(
        _ image: NSImage, in box: CGRect, source: CGRect? = nil, copy: Bool = false,
        repeatX: CGFloat = 1, repeatY: CGFloat = 1
    ) {
        guard !box.isEmpty else { return }
        guard let texture = renderer.texture(image) else {
            failed = true
            return
        }
        let src = source ?? CGRect(origin: .zero, size: image.size)
        let uv = src.applying(
            CGAffineTransform(
                scaleX: CGFloat(texture.width) / image.size.width,
                y: CGFloat(texture.height) / image.size.height))
        append(
            Quad(
                rect: pixels(deviceRect(box)), source: pixels(uv), tint: .one,
                options: Vector(Float(repeatX), Float(repeatY), nearest ? -1 : 0, 0)), texture, copy: copy)
    }

    func button(_ index: Int, _ on: Bool, _ box: CGRect, hot: Bool, pressed: Bool) {
        guard !box.isEmpty else { return }
        if hot { fill(box, NSColor.selectedContentBackgroundColor.withAlphaComponent(pressed ? 0.4 : 0.2), radius: 3) }
        guard let texture = renderer.symbol(index, on, scale) else {
            failed = true
            return
        }
        let side = min(16, box.width, box.height)
        let rect = CGRect(x: box.midX - side / 2, y: box.midY - side / 2, width: side, height: side)
        append(
            Quad(
                rect: pixels(deviceRect(rect)), source: Vector(0, 0, Float(texture.width), Float(texture.height)),
                tint: .one, options: Vector(1, 1, 0, 0)), texture)
    }

    private func glyph(_ key: GlyphKey) -> Glyph? {
        if let cached = renderer.page?.entries[key] { return cached }
        let device = renderer.queue.device
        var id = key.glyph
        let ink = CTFontGetBoundingRectsForGlyphs(key.font, .horizontal, &id, nil, 1)
        guard !ink.isEmpty else { return nil }
        let rect = ink.applying(CGAffineTransform(scaleX: scale, y: scale)).integral.insetBy(dx: -2, dy: -2)
        guard rect.width <= CGFloat(GlyphPage.side), rect.height <= CGFloat(GlyphPage.side) else {
            failed = true
            return nil
        }
        let w = Int(rect.width)
        let h = Int(rect.height)
        let stride = (w * 4 + 255) & ~255
        if upload == nil { upload = buffer.makeBlitCommandEncoder() }
        var slot = renderer.page?.reserve(w, h)
        if slot == nil {
            renderer.page = GlyphPage(device)
            slot = renderer.page?.reserve(w, h)
        }
        let length = stride * h
        if stagingOffset + length > (staging?.length ?? 0) {
            staging = device.makeBuffer(length: max(65536, length), options: .storageModeShared)
            stagingOffset = 0
        }
        guard let page = renderer.page, let slot, let upload, let staging,
            let context = bitmap(w, h, data: staging.contents().advanced(by: stagingOffset), stride: stride)
        else {
            failed = true
            return nil
        }
        context.translateBy(x: -rect.minX, y: -rect.minY)
        context.scaleBy(x: scale, y: scale)
        context.setFillColor(gray: 1, alpha: 1)
        context.setShouldSmoothFonts(key.smooth)
        var zero = CGPoint.zero
        CTFontDrawGlyphs(key.font, &id, &zero, 1, context)
        upload.copy(
            from: staging, sourceOffset: stagingOffset, sourceBytesPerRow: stride, sourceBytesPerImage: stride * h,
            sourceSize: MTLSize(width: w, height: h, depth: 1), to: page.texture,
            destinationSlice: 0, destinationLevel: 0, destinationOrigin: slot)
        stagingOffset += length
        let result = Glyph(
            source: CGRect(x: slot.x, y: slot.y, width: w, height: h),
            offset: CGPoint(x: rect.minX, y: -rect.maxY))
        page.entries[key] = result
        return result
    }

    func text(_ line: CTLine, at point: CGPoint, clip: CGRect) {
        let bounds = deviceRect(clip).integral
        for run in CTLineGetGlyphRuns(line) as! [CTRun] {
            let attrs = CTRunGetAttributes(run) as NSDictionary
            guard let font = attrs[kCTFontAttributeName] as? NSFont else {
                failed = true
                return
            }
            let color: Vector =
                CTFontGetSymbolicTraits(font).contains(.traitColorGlyphs)
                ? .one : tint(attrs[NSAttributedString.Key.foregroundColor] as? NSColor ?? .labelColor)
            let count = CTRunGetGlyphCount(run)
            var ids = [CGGlyph](repeating: 0, count: count)
            var points = [CGPoint](repeating: .zero, count: count)
            CTRunGetGlyphs(run, CFRange(), &ids)
            CTRunGetPositions(run, CFRange(), &points)
            for i in ids.indices {
                guard let g = glyph(GlyphKey(font: font, glyph: ids[i], scale: scale, smooth: !nearest)) else {
                    continue
                }
                let x = ((point.x + points[i].x) * scale + origin.x).rounded() + g.offset.x
                let y = ((point.y - points[i].y) * scale + origin.y).rounded() + g.offset.y
                let rect = CGRect(origin: CGPoint(x: x, y: y), size: g.source.size).intersection(bounds)
                guard !rect.isEmpty else { continue }
                let src = rect.offsetBy(dx: g.source.minX - x, dy: g.source.minY - y)
                append(
                    Quad(rect: pixels(rect), source: pixels(src), tint: color, options: Vector(1, 1, -1, 0)),
                    renderer.page?.texture)
            }
        }
    }

    func encode(to target: MTLTexture) -> Bool {
        upload?.endEncoding()
        guard !failed, !quads.isEmpty,
            let data = renderer.queue.device.makeBuffer(bytes: quads, length: quads.count * MemoryLayout<Quad>.stride)
        else {
            renderer.page = nil
            return false
        }
        let pass = MTLRenderPassDescriptor()
        let attachment = pass.colorAttachments[0]!
        attachment.texture = target
        attachment.loadAction = .clear
        attachment.clearColor = MTLClearColorMake(0, 0, 0, 0)
        attachment.storeAction = .store
        guard let encoder = buffer.makeRenderCommandEncoder(descriptor: pass) else {
            renderer.page = nil
            return false
        }
        var viewport = SIMD2(Float(target.width), Float(target.height))
        encoder.setVertexBytes(&viewport, length: MemoryLayout.size(ofValue: viewport), index: 1)
        encoder.setVertexBuffer(data, offset: 0, index: 0)
        encoder.setFragmentBuffer(data, offset: 0, index: 0)
        for (index, batch) in batches.enumerated() {
            let end = index + 1 < batches.count ? batches[index + 1].start : quads.count
            encoder.setRenderPipelineState(batch.copy ? renderer.replace : renderer.blend)
            encoder.setFragmentTexture(batch.texture, index: 0)
            encoder.drawPrimitives(
                type: .triangleStrip, vertexStart: 0, vertexCount: 4,
                instanceCount: end - batch.start, baseInstance: batch.start)
        }
        encoder.endEncoding()
        return true
    }
}
