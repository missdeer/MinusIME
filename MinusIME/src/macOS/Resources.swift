import UniformTypeIdentifiers
import WebKit

func localResource(dict: Bool) -> URL? {
    let panel = NSOpenPanel()
    panel.allowedContentTypes = (dict ? ["scel", "qcel", "qpyd", "bdict"] : ["ssf", "qpys", "bps", "skn"]).compactMap {
        UTType(filenameExtension: $0, conformingTo: .data)
    }
    return panel.runModal() == .OK ? panel.url : nil
}

final class Resources: NSWindowController, NSWindowDelegate, WKNavigationDelegate, URLSessionDownloadDelegate,
    @unchecked Sendable
{
    // The WebKit window runs in its own process. Only successful changes cross back to IMK.
    static func launch(_ engine: Engine, dict: Bool) {
        let process = Process()
        let events = Pipe()
        process.executableURL = Bundle.main.executableURL
        process.arguments = ["--resources", engine.wubi ? "wubi" : "pinyin", dict ? "cells" : "skins"]
        process.standardOutput = events
        do { try process.run() } catch {
            _ = alert(error.localizedDescription)
            return
        }
        Task { @MainActor in
            defer { try? events.fileHandleForReading.close() }
            do {
                for try await line in events.fileHandleForReading.bytes.lines {
                    if line == "cells" && dict {
                        engine.reload()
                    } else if !dict, let id = UUID(uuidString: line) {
                        let skin = Skin(
                            folder: engine.root.appendingPathComponent("skins").appendingPathComponent(id.uuidString))
                        if !skin.sections.isEmpty { Skin.activate(skin) }
                    }
                }
            } catch { NSLog("资源窗口已断开连接") }
            withExtendedLifetime(process) {}
        }
    }
    var applying = false
    var confirming = false
    func windowShouldClose(_ sender: NSWindow) -> Bool { !applying }
    func windowWillClose(_ notification: Notification) {
        download?.cancel()
        NSApp.terminate(nil)
    }
    let engine: Engine
    let dict: Bool
    let sites: [String]
    var pages = [Int: WKWebView]()
    var page: WKWebView?
    var download: URLSessionDownloadTask?
    let cancel = NSButton(title: "取消下载", target: nil, action: nil)
    let label = NSTextField(labelWithString: "")
    var limit: Int64 { dict ? 64 * 1024 * 1024 : 32 * 1024 * 1024 }
    init(_ e: Engine, dict: Bool) {
        self.engine = e
        self.dict = dict
        sites =
            dict
            ? ["https://cdict.qq.pinyin.cn/", "https://pinyin.sogou.com/dict/", "https://shurufa.baidu.com/dict"]
            : ["https://skin.qq.pinyin.cn/", "https://pinyin.sogou.com/skins/", "https://shurufa.baidu.com/skin"]
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 960, height: 640), styleMask: [.titled, .closable, .resizable],
            backing: .buffered, defer: false)
        super.init(window: window)
        window.delegate = self
        window.title = dict ? e.name + " · 细胞词库" : "减减输入法 · 皮肤"
        window.center()
        window.minSize = NSSize(width: 740, height: 400)
        window.isReleasedWhenClosed = false
        let tabs = NSSegmentedControl(
            labels: ["QQ", "搜狗", "百度"], trackingMode: .selectOne, target: self, action: #selector(selectSite(_:)))
        let local = NSButton(title: dict ? "打开本地词库…" : "打开本地皮肤…", target: self, action: #selector(openLocal))
        cancel.target = self
        cancel.action = #selector(stop)
        cancel.isHidden = true
        label.lineBreakMode = .byTruncatingMiddle
        let bar = NSStackView(views: [
            tabs, NSButton(title: "后退", target: self, action: #selector(back)),
            NSButton(title: "刷新", target: self, action: #selector(reload)), local, cancel, label,
        ])
        bar.frame = NSRect(x: 12, y: 596, width: 936, height: 40)
        bar.autoresizingMask = [.width, .minYMargin]
        window.contentView?.addSubview(bar)
        tabs.selectedSegment = 0
        selectSite(tabs)
    }
    required init?(coder: NSCoder) { fatalError() }
    @objc func back() { page?.goBack() }
    @objc func reload() { page?.reload() }
    @objc func stop() { download?.cancel() }
    @objc func selectSite(_ tabs: NSSegmentedControl) {
        let i = tabs.selectedSegment
        guard sites.indices.contains(i), let view = window?.contentView else { return }
        page?.isHidden = true
        if pages[i] == nil {
            let config = WKWebViewConfiguration()
            config.websiteDataStore = .nonPersistent()
            if i == 2 {
                config.userContentController.addUserScript(
                    WKUserScript(
                        source: String(cString: minusBaiduScript()), injectionTime: .atDocumentStart,
                        forMainFrameOnly: true))
            }
            let web = WKWebView(
                frame: NSRect(x: 0, y: 0, width: view.bounds.width, height: view.bounds.height - 48),
                configuration: config)
            web.autoresizingMask = [.width, .height]
            web.navigationDelegate = self
            pages[i] = web
            view.addSubview(web)
            web.load(URLRequest(url: URL(string: sites[i])!))
        }
        page = pages[i]
        page?.isHidden = false
    }
    @objc func openLocal() {
        guard !applying, download == nil, let url = localResource(dict: dict) else { return }
        apply(url)
    }
    func apply(_ url: URL, temporary: URL? = nil) {
        applying = true
        label.stringValue = dict ? "正在合并词库…" : "正在应用皮肤…"
        let done: (String?) -> Void = { [self] error in
            if let temporary { try? FileManager.default.removeItem(at: temporary) }
            applying = false
            if let error {
                label.stringValue = error
                return
            }
            label.stringValue = dict ? "已合并词库" : "已启用 " + Skin.current.name
            let event = dict ? "cells" : Skin.current.folder?.lastPathComponent ?? ""
            try? FileHandle.standardOutput.write(contentsOf: Data((event + "\n").utf8))
        }
        if dict {
            engine.update(MinusImportCell, name: url.path, completion: done)
        } else {
            Skin.install(url, root: engine.root, completion: done)
        }
    }
    private func request(_ url: URL, in web: WKWebView) -> Bool {
        guard let raw = minusLink(url.absoluteString, dict, 1) else { return false }
        let name = String(cString: raw)
        guard web === page, !applying, !confirming, download == nil else { return true }
        confirming = true
        let confirm: (String) -> Void = { [weak self] title in
            guard let self else { return }
            defer { self.confirming = false }
            guard web === self.page, !self.applying, alert("下载并导入“\(title)”？", confirm: true) else { return }
            let session = URLSession(configuration: .ephemeral, delegate: self, delegateQueue: .main)
            let task = session.downloadTask(with: url)
            task.taskDescription = name
            self.download = task
            self.cancel.isHidden = false
            self.label.stringValue = name
            task.resume()
            session.finishTasksAndInvalidate()
        }
        if !dict, let script = minusSkinPage(url.absoluteString, nil) {
            web.evaluateJavaScript(String(cString: script)) { value, _ in
                if let title = value as? String, let clean = minusSkinPage(url.absoluteString, title) {
                    confirm(String(cString: clean))
                } else {
                    confirm(name)
                }
            }
        } else {
            DispatchQueue.main.async { confirm(name) }
        }
        return true
    }
    func webView(
        _ webView: WKWebView, decidePolicyFor response: WKNavigationResponse,
        decisionHandler: @escaping (WKNavigationResponsePolicy) -> Void
    ) {
        if response.isForMainFrame, let url = response.response.url, request(url, in: webView) {
            decisionHandler(.cancel)
            return
        }
        decisionHandler(response.canShowMIMEType ? .allow : .cancel)
    }
    func webView(_ webView: WKWebView, didFailProvisionalNavigation navigation: WKNavigation!, withError error: Error) {
        if webView === page && (error as NSError).code != NSURLErrorCancelled {
            label.stringValue = error.localizedDescription
        }
    }
    func webView(
        _ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
        decisionHandler: @escaping (WKNavigationActionPolicy) -> Void
    ) {
        guard let url = action.request.url else {
            decisionHandler(.cancel)
            return
        }
        if action.sourceFrame.isMainFrame && request(url, in: webView) {
            decisionHandler(.cancel)
        } else if action.targetFrame?.isMainFrame != false {
            let allow = minusLink(url.absoluteString, dict, 0) != nil
            if allow && action.targetFrame == nil { webView.load(action.request) }
            decisionHandler(allow && action.targetFrame != nil ? .allow : .cancel)
        } else {
            decisionHandler(url.scheme == "https" ? .allow : .cancel)
        }
    }
    func urlSession(
        _ session: URLSession, task: URLSessionTask, willPerformHTTPRedirection response: HTTPURLResponse,
        newRequest request: URLRequest, completionHandler: @escaping (URLRequest?) -> Void
    ) {
        guard dict, response.statusCode == 302, response.url?.host == "cdict.qq.pinyin.cn", let url = request.url,
            let redirect = minusLink(url.absoluteString, true, 2), let safe = URL(string: String(cString: redirect))
        else {
            completionHandler(nil)
            return
        }
        completionHandler(URLRequest(url: safe))
    }
    func urlSession(
        _ session: URLSession, downloadTask: URLSessionDownloadTask, didWriteData bytesWritten: Int64,
        totalBytesWritten: Int64, totalBytesExpectedToWrite: Int64
    ) {
        if totalBytesWritten > limit || totalBytesExpectedToWrite > limit { downloadTask.cancel() }
        label.stringValue = "已下载 " + ByteCountFormatter.string(fromByteCount: totalBytesWritten, countStyle: .file)
    }
    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
        label.stringValue = "下载失败"
        guard (downloadTask.response as? HTTPURLResponse)?.statusCode == 200, let name = downloadTask.taskDescription,
            downloadTask.countOfBytesReceived <= limit
        else { return }
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)

            let url = folder.appendingPathComponent(name)
            try FileManager.default.moveItem(at: location, to: url)
            apply(url, temporary: folder)
        } catch {
            try? FileManager.default.removeItem(at: folder)
            label.stringValue = error.localizedDescription
        }
    }
    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        download = nil
        cancel.isHidden = true
        if let error { label.stringValue = error.localizedDescription }
    }
}
