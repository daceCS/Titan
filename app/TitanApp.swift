// SPDX-License-Identifier: GPL-2.0-or-later
// Titan.app: a native window around the simulator's built-in IDE.
// Starts the bundled `titan gui` server on a free local port, with the
// workspace folder (~/Documents/Titan, or the folder opened last) as its
// working directory, and shows the page in a WKWebView. File > Open File and
// Open Folder use the Finder dialog and hand the choice to the page. The server
// stops when the app quits.
import Cocoa
import UniformTypeIdentifiers
import WebKit

final class AppDelegate: NSObject, NSApplicationDelegate, WKUIDelegate, WKNavigationDelegate, WKScriptMessageHandler {
  var window: NSWindow!
  var webView: WKWebView!
  var server: Process?
  var terminating = false
  var port: UInt16 = 0
  // ~/Documents/Titan; an existing ~/Documents/MIPS from before the app was called Titan is kept in use.
  let workspace: URL = {
    let docs = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Documents", isDirectory: true)
    let titan = docs.appendingPathComponent("Titan", isDirectory: true)
    let old = docs.appendingPathComponent("MIPS", isDirectory: true)
    var isDir: ObjCBool = false
    if !FileManager.default.fileExists(atPath: titan.path),
       FileManager.default.fileExists(atPath: old.path, isDirectory: &isDir), isDir.boolValue { return old }
    return titan
  }()
  // The folder shown in the Explorer; remembered between launches.
  var currentFolder: URL!

  func applicationDidFinishLaunching(_ note: Notification) {
    buildMenu()
    prepareWorkspace()
    currentFolder = workspace
    var isDir: ObjCBool = false
    if let last = UserDefaults.standard.string(forKey: "folder"),
       FileManager.default.fileExists(atPath: last, isDirectory: &isDir), isDir.boolValue {
      currentFolder = URL(fileURLWithPath: last, isDirectory: true)
    }

    let config = WKWebViewConfiguration()
    config.userContentController.add(self, name: "mips")
    webView = WKWebView(frame: .zero, configuration: config)
    webView.uiDelegate = self
    webView.navigationDelegate = self

    window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 1400, height: 900),
                      styleMask: [.titled, .closable, .miniaturizable, .resizable],
                      backing: .buffered, defer: false)
    window.title = "Titan"
    window.contentView = webView
    window.setFrameAutosaveName("TitanMainWindow")
    window.center()
    window.makeKeyAndOrderFront(nil)
    NSApp.activate(ignoringOtherApps: true)

    do {
      try startServer()
    } catch {
      fail("Could not start the simulator: \(error.localizedDescription)")
      return
    }
    waitForServer(attempts: 100)
  }

  func applicationShouldTerminateAfterLastWindowClosed(_ app: NSApplication) -> Bool { true }

  func applicationWillTerminate(_ note: Notification) {
    terminating = true
    if let s = server, s.isRunning { s.terminate(); s.waitUntilExit() }
  }

  // MARK: workspace

  func prepareWorkspace() {
    let fm = FileManager.default
    try? fm.createDirectory(at: workspace, withIntermediateDirectories: true)
    // Seed the bundled examples once; never overwrite the user's files.
    guard let examples = Bundle.main.resourceURL?.appendingPathComponent("examples"),
          let items = try? fm.contentsOfDirectory(at: examples, includingPropertiesForKeys: nil) else { return }
    for src in items {
      let dst = workspace.appendingPathComponent(src.lastPathComponent)
      if !fm.fileExists(atPath: dst.path) { try? fm.copyItem(at: src, to: dst) }
    }
  }

  // MARK: server

  func freePort() -> UInt16 {
    let fd = socket(AF_INET, SOCK_STREAM, 0)
    defer { Darwin.close(fd) }
    var addr = sockaddr_in()
    addr.sin_family = sa_family_t(AF_INET)
    addr.sin_addr.s_addr = inet_addr("127.0.0.1")
    addr.sin_port = 0
    var len = socklen_t(MemoryLayout<sockaddr_in>.size)
    _ = withUnsafeMutablePointer(to: &addr) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { Darwin.bind(fd, $0, len) }
    }
    _ = withUnsafeMutablePointer(to: &addr) {
      $0.withMemoryRebound(to: sockaddr.self, capacity: 1) { getsockname(fd, $0, &len) }
    }
    return UInt16(bigEndian: addr.sin_port)
  }

  func startServer() throws {
    guard let bin = Bundle.main.url(forAuxiliaryExecutable: "titan-engine") else {
      throw NSError(domain: "Titan", code: 1, userInfo: [NSLocalizedDescriptionKey: "the titan binary is missing from the app bundle"])
    }
    port = freePort()
    let p = Process()
    p.executableURL = bin
    p.arguments = ["gui", String(port), "--no-open"]
    p.currentDirectoryURL = currentFolder
    p.standardOutput = FileHandle.nullDevice
    p.terminationHandler = { [weak self] proc in
      DispatchQueue.main.async {
        guard let self = self, !self.terminating else { return }
        self.fail("The simulator stopped unexpectedly (exit code \(proc.terminationStatus)).")
      }
    }
    try p.run()
    server = p
  }

  var url: URL { URL(string: "http://127.0.0.1:\(port)/")! }

  func waitForServer(attempts: Int) {
    var req = URLRequest(url: url.appendingPathComponent("api/config"))
    req.timeoutInterval = 0.5
    URLSession.shared.dataTask(with: req) { [weak self] _, resp, _ in
      DispatchQueue.main.async {
        guard let self = self else { return }
        if (resp as? HTTPURLResponse)?.statusCode == 200 {
          self.webView.load(URLRequest(url: self.url))
        } else if attempts > 0 {
          DispatchQueue.main.asyncAfter(deadline: .now() + 0.05) { self.waitForServer(attempts: attempts - 1) }
        } else {
          self.fail("The simulator did not start.")
        }
      }
    }.resume()
  }

  func fail(_ message: String) {
    let a = NSAlert()
    a.messageText = "Titan"
    a.informativeText = message
    a.alertStyle = .critical
    a.runModal()
    NSApp.terminate(nil)
  }

  // MARK: page title -> window title

  func webView(_ webView: WKWebView, didFinish navigation: WKNavigation!) {
    webView.evaluateJavaScript("document.title") { [weak self] t, _ in
      if let t = t as? String, !t.isEmpty { self?.window.title = t }
    }
    titleObserver = webView.observe(\.title, options: [.new]) { [weak self] wv, _ in
      if let t = wv.title, !t.isEmpty { self?.window.title = t }
    }
  }
  var titleObserver: NSKeyValueObservation?

  // MARK: Camera tool

  // The page asks for the webcam (Tools > Camera). Only the IDE's own page on
  // 127.0.0.1 gets it, and only the camera; macOS still asks the user once.
  func webView(_ webView: WKWebView, requestMediaCapturePermissionFor origin: WKSecurityOrigin,
               initiatedByFrame frame: WKFrameInfo, type: WKMediaCaptureType,
               decisionHandler: @escaping (WKPermissionDecision) -> Void) {
    decisionHandler(origin.host == "127.0.0.1" && type == .camera ? .grant : .deny)
  }

  // MARK: JavaScript dialogs (alert / confirm / prompt)

  func webView(_ webView: WKWebView, runJavaScriptAlertPanelWithMessage message: String,
               initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping () -> Void) {
    let a = NSAlert()
    a.messageText = message
    a.addButton(withTitle: "OK")
    a.beginSheetModal(for: window) { _ in completionHandler() }
  }

  func webView(_ webView: WKWebView, runJavaScriptConfirmPanelWithMessage message: String,
               initiatedByFrame frame: WKFrameInfo, completionHandler: @escaping (Bool) -> Void) {
    let a = NSAlert()
    a.messageText = message
    a.addButton(withTitle: "OK")
    a.addButton(withTitle: "Cancel")
    a.beginSheetModal(for: window) { completionHandler($0 == .alertFirstButtonReturn) }
  }

  func webView(_ webView: WKWebView, runJavaScriptTextInputPanelWithPrompt prompt: String,
               defaultText: String?, initiatedByFrame frame: WKFrameInfo,
               completionHandler: @escaping (String?) -> Void) {
    let a = NSAlert()
    a.messageText = prompt
    let field = NSTextField(frame: NSRect(x: 0, y: 0, width: 280, height: 24))
    field.stringValue = defaultText ?? ""
    a.accessoryView = field
    a.addButton(withTitle: "OK")
    a.addButton(withTitle: "Cancel")
    a.window.initialFirstResponder = field
    a.beginSheetModal(for: window) { completionHandler($0 == .alertFirstButtonReturn ? field.stringValue : nil) }
  }

  // MARK: Open File / Open Folder (Finder dialog) and messages from the page

  func userContentController(_ controller: WKUserContentController, didReceive message: WKScriptMessage) {
    guard let body = message.body as? [String: Any], let cmd = body["cmd"] as? String else { return }
    switch cmd {
    case "openFile": openFile(nil)
    case "openFolder": openFolder(nil)
    case "folder":   // the page switched folders: remember it for the next launch
      if let path = body["path"] as? String, !path.isEmpty {
        currentFolder = URL(fileURLWithPath: path, isDirectory: true)
        UserDefaults.standard.set(path, forKey: "folder")
      }
    default: break
    }
  }

  @objc func openFile(_ sender: Any?) {
    let panel = NSOpenPanel()
    panel.title = "Open File"
    panel.prompt = "Open"
    panel.canChooseFiles = true
    panel.canChooseDirectories = false
    panel.allowsMultipleSelection = false
    panel.allowedContentTypes = ["asm", "s"].compactMap { UTType(filenameExtension: $0) }
    panel.directoryURL = currentFolder
    panel.beginSheetModal(for: window) { [weak self] r in
      guard r == .OK, let url = panel.url else { return }
      self?.tellPage(folder: url.deletingLastPathComponent().path, file: url.lastPathComponent)
    }
  }

  @objc func openFolder(_ sender: Any?) {
    let panel = NSOpenPanel()
    panel.title = "Open Folder"
    panel.prompt = "Open"
    panel.canChooseFiles = false
    panel.canChooseDirectories = true
    panel.canCreateDirectories = true
    panel.allowsMultipleSelection = false
    panel.directoryURL = currentFolder
    panel.beginSheetModal(for: window) { [weak self] r in
      guard r == .OK, let url = panel.url else { return }
      self?.tellPage(folder: url.path, file: nil)
    }
  }

  func tellPage(folder: String, file: String?) {
    let args: [Any] = [folder, file ?? NSNull()]
    guard let data = try? JSONSerialization.data(withJSONObject: args),
          let json = String(data: data, encoding: .utf8) else { return }
    webView.evaluateJavaScript("window.mipsNativeOpen && window.mipsNativeOpen(...\(json))")
  }

  // MARK: menu

  @objc func showAgentSetup(_ sender: Any?) { webView.evaluateJavaScript("window.showAgentSetup && showAgentSetup()") }
  @objc func showChat(_ sender: Any?) { webView.evaluateJavaScript("window.showChat && showChat()") }

  @objc func showWorkspace(_ sender: Any?) { NSWorkspace.shared.open(currentFolder ?? workspace) }
  @objc func reloadPage(_ sender: Any?) { webView.reload() }

  func buildMenu() {
    let main = NSMenu()

    let appItem = NSMenuItem()
    let appMenu = NSMenu()
    appMenu.addItem(withTitle: "About Titan", action: #selector(NSApplication.orderFrontStandardAboutPanel(_:)), keyEquivalent: "")
    appMenu.addItem(.separator())
    appMenu.addItem(withTitle: "Hide Titan", action: #selector(NSApplication.hide(_:)), keyEquivalent: "h")
    appMenu.addItem(withTitle: "Quit Titan", action: #selector(NSApplication.terminate(_:)), keyEquivalent: "q")
    appItem.submenu = appMenu
    main.addItem(appItem)

    let fileItem = NSMenuItem()
    let fileMenu = NSMenu(title: "File")
    fileMenu.addItem(withTitle: "Open File…", action: #selector(openFile(_:)), keyEquivalent: "o").target = self
    fileMenu.addItem(withTitle: "Open Folder…", action: #selector(openFolder(_:)), keyEquivalent: "O").target = self
    fileMenu.addItem(.separator())
    let ws = fileMenu.addItem(withTitle: "Show Folder in Finder", action: #selector(showWorkspace(_:)), keyEquivalent: "")
    ws.target = self
    fileMenu.addItem(withTitle: "Close Window", action: #selector(NSWindow.performClose(_:)), keyEquivalent: "w")
    fileItem.submenu = fileMenu
    main.addItem(fileItem)

    let editItem = NSMenuItem()
    let editMenu = NSMenu(title: "Edit")
    editMenu.addItem(withTitle: "Undo", action: Selector(("undo:")), keyEquivalent: "z")
    editMenu.addItem(withTitle: "Redo", action: Selector(("redo:")), keyEquivalent: "Z")
    editMenu.addItem(.separator())
    editMenu.addItem(withTitle: "Cut", action: #selector(NSText.cut(_:)), keyEquivalent: "x")
    editMenu.addItem(withTitle: "Copy", action: #selector(NSText.copy(_:)), keyEquivalent: "c")
    editMenu.addItem(withTitle: "Paste", action: #selector(NSText.paste(_:)), keyEquivalent: "v")
    editMenu.addItem(withTitle: "Select All", action: #selector(NSText.selectAll(_:)), keyEquivalent: "a")
    editItem.submenu = editMenu
    main.addItem(editItem)

    let viewItem = NSMenuItem()
    let viewMenu = NSMenu(title: "View")
    let rl = viewMenu.addItem(withTitle: "Reload", action: #selector(reloadPage(_:)), keyEquivalent: "r")
    rl.target = self
    let chat = viewMenu.addItem(withTitle: "AI Chat", action: #selector(showChat(_:)), keyEquivalent: "i")
    chat.keyEquivalentModifierMask = [.command, .control]
    chat.target = self
    viewMenu.addItem(withTitle: "Enter Full Screen", action: #selector(NSWindow.toggleFullScreen(_:)), keyEquivalent: "f")
      .keyEquivalentModifierMask = [.command, .control]
    viewItem.submenu = viewMenu
    main.addItem(viewItem)

    let winItem = NSMenuItem()
    let winMenu = NSMenu(title: "Window")
    winMenu.addItem(withTitle: "Minimize", action: #selector(NSWindow.performMiniaturize(_:)), keyEquivalent: "m")
    winItem.submenu = winMenu
    main.addItem(winItem)
    NSApp.windowsMenu = winMenu

    let helpItem = NSMenuItem()
    let helpMenu = NSMenu(title: "Help")
    helpMenu.addItem(withTitle: "AI Chat", action: #selector(showChat(_:)), keyEquivalent: "").target = self
    helpMenu.addItem(withTitle: "Connect Coding Agents…", action: #selector(showAgentSetup(_:)), keyEquivalent: "").target = self
    helpItem.submenu = helpMenu
    main.addItem(helpItem)
    NSApp.helpMenu = helpMenu

    NSApp.mainMenu = main
  }
}

let app = NSApplication.shared
let delegate = AppDelegate()
app.delegate = delegate
app.setActivationPolicy(.regular)
app.run()
