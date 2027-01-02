import InputMethodKit

let app = NSApplication.shared
let args = CommandLine.arguments
if args.count == 4 && args[1] == "--resources" {
    guard let engine = Engine(args[2] == "wubi") else { exit(1) }
    let resources = Resources(engine, dict: args[3] == "cells")
    app.setActivationPolicy(.accessory)
    resources.showWindow(nil)
    app.activate()
    resources.window?.orderFrontRegardless()
    withExtendedLifetime(resources) { app.run() }
    exit(0)
}
let bundle = Bundle.main
guard let connection = bundle.object(forInfoDictionaryKey: "InputMethodConnectionName") as? String,
    let server = IMKServer(name: connection, bundleIdentifier: bundle.bundleIdentifier)
else {
    fatalError("无法启动减减输入法服务")
}
withExtendedLifetime(server) { app.run() }
