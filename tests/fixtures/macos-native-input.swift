import AppKit
import ApplicationServices
import CoreGraphics
import Foundation

// All coordinates are relative to the test browser's foremost ordinary window.
let args = Array(CommandLine.arguments.dropFirst())
guard args.count >= 2, let pid = Int32(args[0]), pid > 1,
      let app = NSRunningApplication(processIdentifier: pid), !app.isTerminated else {
    exit(2)
}
guard CGPreflightPostEventAccess() else {
    fputs("The hosted GUI session denied Quartz event posting.\n", stderr)
    exit(3)
}
let action = args[1]
let pickerOperation = ["select-file", "save-in-directory", "cancel-file-picker", "picker-state"].contains(action)
guard app.isActive && (pickerOperation || NSWorkspace.shared.frontmostApplication?.processIdentifier == pid) else {
    fputs("The acceptance browser is not the foreground application.\n", stderr)
    exit(4)
}
let windows = CGWindowListCopyWindowInfo([.optionOnScreenOnly, .excludeDesktopElements],
                                         kCGNullWindowID) as? [[String: Any]]
guard let window = windows?.first(where: {
    ($0[kCGWindowOwnerPID as String] as? NSNumber)?.int32Value == pid &&
    ($0[kCGWindowLayer as String] as? NSNumber)?.intValue == 0
}), let windowId = window[kCGWindowNumber as String] as? NSNumber,
    let source = CGEventSource(stateID: .combinedSessionState) else {
    exit(5)
}

func deliver(_ down: CGEvent?, _ up: CGEvent?) {
    guard let down, let up else { exit(5) }
    down.post(tap: .cgSessionEventTap)
    Thread.sleep(forTimeInterval: 0.05)
    up.post(tap: .cgSessionEventTap)
}

func sendKey(_ key: CGKeyCode, flags: CGEventFlags = []) {
    guard let down = CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: true),
          let up = CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: false) else { exit(5) }
    down.flags = flags
    up.flags = flags
    deliver(down, up)
}

func sendText(_ text: String) {
    let keys: [Character: CGKeyCode] = [
        "a": 0, "s": 1, "d": 2, "f": 3, "h": 4, "g": 5, "z": 6, "x": 7,
        "c": 8, "v": 9, "b": 11, "q": 12, "w": 13, "e": 14, "r": 15,
        "y": 16, "t": 17, "1": 18, "2": 19, "3": 20, "4": 21, "6": 22,
        "5": 23, "=": 24, "9": 25, "7": 26, "-": 27, "8": 28, "0": 29,
        "o": 31, "u": 32, "i": 34, "p": 35, "l": 37, "j": 38, "k": 40,
        ";": 41, "/": 44, "n": 45, "m": 46, ".": 47, " ": 49,
    ]
    let shifted: [Character: Character] = [":": ";", "?": "/", "&": "7", "_": "-"]
    guard !text.isEmpty, text.utf8.count <= 1024, text.utf8.allSatisfy({ $0 < 128 }) else { exit(2) }
    for character in text {
        let base = shifted[character] ?? Character(character.lowercased())
        guard let code = keys[base], app.isActive,
              let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false) else { exit(2) }
        let flags: CGEventFlags = character != base ? .maskShift : []
        down.flags = flags
        up.flags = flags
        deliver(down, up)
    }
}

func windowPoint(_ xArg: String, _ yArg: String) -> CGPoint {
    guard let x = Int(xArg), let y = Int(yArg),
          let frame = window[kCGWindowBounds as String] as? [String: NSNumber],
          let left = frame["X"], let top = frame["Y"],
          let width = frame["Width"], let height = frame["Height"],
          x >= 0, y >= 0, x < width.intValue, y < height.intValue else {
        let boundsText = String(describing: window[kCGWindowBounds as String] ?? "missing")
        fputs("Quartz point (\(xArg), \(yArg)) is outside browser window bounds " +
              "(\(boundsText)).\n", stderr)
        exit(2)
    }
    return CGPoint(x: left.doubleValue + Double(x), y: top.doubleValue + Double(y))
}

switch args[1] {
case "select-file", "save-in-directory":
    var directory: ObjCBool = false
    guard args.count == 3, FileManager.default.fileExists(atPath: args[2], isDirectory: &directory),
          directory.boolValue == (action == "save-in-directory") else { exit(2) }
    // Both panels support Go to Folder. For saving, keep the suggested filename.
    sendKey(5, flags: [.maskCommand, .maskShift])
    Thread.sleep(forTimeInterval: 0.35)
    sendText(args[2])
    Thread.sleep(forTimeInterval: 0.2)
    sendKey(36)
    Thread.sleep(forTimeInterval: 0.5)
    sendKey(36)
    Thread.sleep(forTimeInterval: 0.5)
case "cancel-file-picker" where args.count == 2:
    sendKey(53)
case "picker-state" where args.count == 3:
    guard AXIsProcessTrusted() else { exit(3) }
    func attribute(_ element: AXUIElement, _ name: CFString) -> CFTypeRef? {
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(element, name, &value) == .success ? value : nil
    }
    func childElement(_ element: AXUIElement, _ name: CFString) -> AXUIElement? {
        guard let value = attribute(element, name), CFGetTypeID(value) == AXUIElementGetTypeID() else { return nil }
        return (value as! AXUIElement)
    }
    let system = AXUIElementCreateSystemWide()
    let systemFocused = childElement(system, kAXFocusedUIElementAttribute as CFString)
    let systemRole = systemFocused.flatMap { attribute($0, kAXRoleAttribute as CFString) as? String } ?? ""
    let systemWindow = childElement(system, kAXFocusedWindowAttribute as CFString)
    let browser = AXUIElementCreateApplication(pid)
    let focusedWindow = childElement(browser, kAXFocusedWindowAttribute as CFString)
    var nodes = [focusedWindow, systemWindow].compactMap { $0 }
    var visited = 0
    var openButtons = 0
    var textFields = 0
    var sheets = 0
    var expectedPathField = false
    while let element = nodes.popLast() {
        visited += 1
        guard visited <= 10000 else { exit(5) }
        let role = attribute(element, kAXRoleAttribute as CFString) as? String ?? ""
        if role == (kAXButtonRole as String),
           (attribute(element, kAXTitleAttribute as CFString) as? String) == "Open" {
            openButtons += 1
        }
        if role == (kAXSheetRole as String) { sheets += 1 }
        if role == (kAXTextFieldRole as String) {
            textFields += 1
            expectedPathField = expectedPathField || (attribute(element, kAXValueAttribute as CFString) as? String) == args[2]
        }
        if let children = attribute(element, kAXChildrenAttribute as CFString) as? [AXUIElement] {
            nodes.append(contentsOf: children)
        }
    }
    let browserFrontmost = NSWorkspace.shared.frontmostApplication?.processIdentifier == pid
    print("{\"focusedRole\":\"\(systemRole)\",\"browserFrontmost\":\(browserFrontmost)," +
          "\"openButtons\":\(openButtons),\"textFields\":\(textFields),\"sheets\":\(sheets)," +
          "\"expectedPathField\":\(expectedPathField),\"visited\":\(visited)}")
case "dialog-state" where args.count == 3:
    guard AXIsProcessTrusted() else {
        fputs("The hosted GUI session denied accessibility inspection.\n", stderr)
        exit(3)
    }
    func attribute(_ element: AXUIElement, _ name: CFString) -> CFTypeRef? {
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(element, name, &value) == .success ? value : nil
    }
    guard let focused = attribute(AXUIElementCreateApplication(pid), kAXFocusedWindowAttribute as CFString),
          CFGetTypeID(focused) == AXUIElementGetTypeID(),
          let frame = window[kCGWindowBounds as String] as? [String: NSNumber],
          let left = frame["X"], let top = frame["Y"],
          let windowWidth = frame["Width"], let windowHeight = frame["Height"] else { exit(5) }
    let prompt = "Reopen the URL from \(args[2]) in the selected Space? The source tab will stay here."
    func elements(in roots: [AXUIElement]) -> [AXUIElement] {
        var nodes = roots
        var result: [AXUIElement] = []
        while let element = nodes.popLast() {
            if result.contains(where: { CFEqual($0, element) }) { continue }
            result.append(element)
            guard result.count <= 10000 else { exit(5) }
            if let children = attribute(element, kAXChildrenAttribute as CFString) as? [AXUIElement] {
                nodes.append(contentsOf: children)
            }
            if let sheets = attribute(element, "AXSheets" as CFString) as? [AXUIElement] {
                nodes.append(contentsOf: sheets)
            }
        }
        return result
    }
    func labels(_ element: AXUIElement) -> [String] {
        [kAXTitleAttribute, kAXValueAttribute, kAXDescriptionAttribute].compactMap {
            attribute(element, $0 as CFString) as? String
        }
    }
    func center(_ element: AXUIElement) -> [String: Int]? {
        guard let pos = attribute(element, kAXPositionAttribute as CFString),
              let size = attribute(element, kAXSizeAttribute as CFString),
              CFGetTypeID(pos) == AXValueGetTypeID(), CFGetTypeID(size) == AXValueGetTypeID() else { return nil }
        var point = CGPoint.zero
        var extent = CGSize.zero
        guard AXValueGetValue(pos as! AXValue, .cgPoint, &point),
              AXValueGetValue(size as! AXValue, .cgSize, &extent),
              extent.width > 0, extent.height > 0 else { return nil }
        let x = Int(point.x + extent.width / 2 - left.doubleValue)
        let y = Int(point.y + extent.height / 2 - top.doubleValue)
        guard x >= 0, y >= 0, x < windowWidth.intValue, y < windowHeight.intValue else { return nil }
        return ["x": x, "y": y]
    }
    let root = focused as! AXUIElement
    let rootScope = elements(in: [root])
    let directSheetRoots = (attribute(root, "AXSheets" as CFString) as? [AXUIElement]) ?? []
    let nestedSheetRoots = rootScope.filter {
        (attribute($0, kAXRoleAttribute as CFString) as? String) == (kAXSheetRole as String)
    }
    let sheetRoots = directSheetRoots + nestedSheetRoots
    let matchingSheet = sheetRoots.first { sheet in
        elements(in: [sheet]).contains { labels($0).contains(where: { $0.contains(prompt) }) }
    }
    // Prefer the matching modal's own tree. Fall back to the focused window
    // only when the prompt is not exposed as a sheet by AX.
    let scope = matchingSheet.map { elements(in: [$0]) } ?? rootScope
    let promptVisible = scope.contains { labels($0).contains(where: { $0.contains(prompt) }) }
    var cancelCenter: [String: Int]?
    var yesCenter: [String: Int]?
    for element in scope where (attribute(element, kAXRoleAttribute as CFString) as? String) == (kAXButtonRole as String) {
        let buttonLabels = labels(element)
        if buttonLabels.contains("Cancel") { cancelCenter = center(element) }
        if buttonLabels.contains("Yes") { yesCenter = center(element) }
    }
    let cancelVisible = cancelCenter != nil
    let yesVisible = yesCenter != nil
    var output: [String: Any] = [
        "promptVisible": promptVisible,
        "cancelVisible": cancelVisible,
        "yesVisible": yesVisible,
        "visited": scope.count,
    ]
    if let cancelCenter { output["cancelCenter"] = cancelCenter }
    if let yesCenter { output["yesCenter"] = yesCenter }
    guard let data = try? JSONSerialization.data(withJSONObject: output, options: [.sortedKeys]),
          let json = String(data: data, encoding: .utf8) else { exit(5) }
    print(json)
case "button-center", "tab-center", "field-center", "focus-button":
    guard args.count >= 3 else { exit(2) }
    guard AXIsProcessTrusted() else {
        fputs("The hosted GUI session denied accessibility inspection.\n", stderr)
        exit(3)
    }
    func attribute(_ element: AXUIElement, _ name: CFString) -> CFTypeRef? {
        var value: CFTypeRef?
        return AXUIElementCopyAttributeValue(element, name, &value) == .success ? value : nil
    }
    let browser = AXUIElementCreateApplication(pid)
    guard let focused = attribute(browser, kAXFocusedWindowAttribute as CFString),
          CFGetTypeID(focused) == AXUIElementGetTypeID(),
          let frame = window[kCGWindowBounds as String] as? [String: NSNumber],
          let left = frame["X"], let top = frame["Y"],
          let windowWidth = frame["Width"], let windowHeight = frame["Height"] else { exit(5) }
    var nodes = [focused as! AXUIElement]
    let names = Set(args.dropFirst(2))
    var centers: [CGPoint] = []
    var focusTargets: [(AXUIElement, String)] = []
    var visited = 0
    var candidates = 0
    let windowRect = CGRect(x: left.doubleValue, y: top.doubleValue,
                            width: windowWidth.doubleValue, height: windowHeight.doubleValue)
    func accessibleRect(_ element: AXUIElement) -> CGRect? {
        guard let pos = attribute(element, kAXPositionAttribute as CFString),
              let size = attribute(element, kAXSizeAttribute as CFString),
              CFGetTypeID(pos) == AXValueGetTypeID(), CFGetTypeID(size) == AXValueGetTypeID() else {
            return nil
        }
        var point = CGPoint.zero
        var extent = CGSize.zero
        guard AXValueGetValue(pos as! AXValue, .cgPoint, &point),
              AXValueGetValue(size as! AXValue, .cgSize, &extent),
              extent.width > 0, extent.height > 0 else { return nil }
        return CGRect(origin: point, size: extent)
    }
    while let element = nodes.popLast() {
        visited += 1
        guard visited <= 30000 else { exit(5) }
        let role = attribute(element, kAXRoleAttribute as CFString) as? String
        if action == "tab-center" && role == "AXWebArea" { continue }
        let isCandidate = action == "tab-center"
            ? role == (kAXRadioButtonRole as String) &&
                attribute(element, kAXSubroleAttribute as CFString) as? String == "AXTabButton"
            : role == (action == "field-center" ? kAXTextFieldRole : kAXButtonRole) as String
        if isCandidate {
            candidates += 1
            let labels = [kAXTitleAttribute, kAXDescriptionAttribute].compactMap {
                attribute(element, $0 as CFString) as? String
            }
            // Chromium can append status or memory information to a tab title.
            // Admit a decorated tab only when its requested title is unique.
            let matchesName = labels.contains { label in
                names.contains(label) || (action == "tab-center" && names.contains { label.contains($0) })
            }
            if action == "focus-button", let label = labels.first(where: { names.contains($0) }) {
                focusTargets.append((element, label))
            }
            if matchesName {
                if action == "tab-center" &&
                   AXUIElementPerformAction(element, "AXScrollToVisible" as CFString) == .success {
                    // This scrolls the matched chip's tab-strip container only;
                    // it does not activate the chip or select another tab.
                    Thread.sleep(forTimeInterval: 0.05)
                }
                guard let tabRect = accessibleRect(element) else { continue }
                let visible = tabRect.intersection(windowRect)
                if action == "tab-center" {
                    guard !visible.isNull, !visible.isEmpty else { continue }
                    centers.append(CGPoint(x: visible.midX - left.doubleValue,
                                           y: visible.midY - top.doubleValue))
                } else {
                    centers.append(CGPoint(x: tabRect.midX - left.doubleValue,
                                           y: tabRect.midY - top.doubleValue))
                }
            }
        }
        if let children = attribute(element, kAXChildrenAttribute as CFString) as? [AXUIElement] {
            nodes.append(contentsOf: children)
        }
    }
    if action == "focus-button" {
        guard focusTargets.count == 1 else {
            fputs("AX focus lookup visited \(visited) elements and found \(focusTargets.count) named buttons.\n", stderr)
            exit(5)
        }
        let (target, label) = focusTargets[0]
        let system = AXUIElementCreateSystemWide()
        var visitedRoles = Set<String>()
        func focusedItem() -> AXUIElement? {
            guard let item = attribute(system, kAXFocusedUIElementAttribute as CFString),
                  CFGetTypeID(item) == AXUIElementGetTypeID() else { return nil }
            let focused = item as! AXUIElement
            if let role = attribute(focused, kAXRoleAttribute as CFString) as? String {
                visitedRoles.insert(role)
            }
            return focused
        }
        func targetHasFocus() -> Bool {
            if let focused = focusedItem(), CFEqual(focused, target) { return true }
            return (attribute(target, kAXFocusedAttribute as CFString) as? Bool) == true
        }
        // Chromium's macOS next-pane shortcut enters the tab strip; Tab moves
        // through its controls. Stop only when Accessibility identifies the target.
        let deadline = Date().addingTimeInterval(15)
        for _ in 0..<8 {
            if targetHasFocus() || Date() >= deadline { break }
            sendKey(125, flags: [.maskCommand, .maskAlternate])
            Thread.sleep(forTimeInterval: 0.10)
            var seen: [AXUIElement] = []
            for _ in 0..<32 {
                if targetHasFocus() || Date() >= deadline { break }
                if let focused = focusedItem() {
                    if seen.contains(where: { CFEqual($0, focused) }) { break }
                    seen.append(focused)
                }
                sendKey(48)
                Thread.sleep(forTimeInterval: 0.06)
            }
        }
        guard targetHasFocus() else {
            fputs("Keyboard traversal did not reach the named button. AX roles: \(visitedRoles.sorted()).\n", stderr)
            exit(5)
        }
        print(label)
    } else if centers.count == 1 {
        print(Int(centers[0].x), Int(centers[0].y))
    } else {
        fputs("AX visited \(visited) elements, \(candidates) role candidates, \(centers.count) matches.\n", stderr)
    }
case "focus" where args.count == 2:
    print(windowId.uint32Value)
case "enter", "space":
    guard args.count == 2 else { exit(2) }
    let key: CGKeyCode = action == "enter" ? 36 : 49
    deliver(CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: true),
            CGEvent(keyboardEventSource: source, virtualKey: key, keyDown: false))
case "new-tab", "close-tab", "address":
    guard args.count == 2 else { exit(2) }
    let code: CGKeyCode = args[1] == "new-tab" ? 17 : (args[1] == "close-tab" ? 13 : 37)
    let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true)
    let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false)
    down?.flags = .maskCommand
    up?.flags = .maskCommand
    deliver(down, up)
case "type" where args.count == 3:
    let text = args[2]
    // The hosted Mac uses the US keyboard layout. Native omnibox controls
    // resolve physical keys differently from ordinary web text inputs.
    let keys: [Character: CGKeyCode] = [
        "a": 0, "s": 1, "d": 2, "f": 3, "h": 4, "g": 5, "z": 6, "x": 7,
        "c": 8, "v": 9, "b": 11, "q": 12, "w": 13, "e": 14, "r": 15,
        "y": 16, "t": 17, "1": 18, "2": 19, "3": 20, "4": 21, "6": 22,
        "5": 23, "=": 24, "9": 25, "7": 26, "-": 27, "8": 28, "0": 29,
        "o": 31, "u": 32, "i": 34, "p": 35, "l": 37, "j": 38, "k": 40,
        ";": 41, "/": 44, "n": 45, "m": 46, ".": 47, " ": 49,
    ]
    let shifted: [Character: Character] = [":": ";", "?": "/", "&": "7", "_": "-"]
    guard !text.isEmpty, text.utf8.count <= 256, text.utf8.allSatisfy({ $0 < 128 }) else { exit(2) }
    for character in text {
        let base = shifted[character] ?? Character(character.lowercased())
        guard let code = keys[base], app.isActive,
              let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false) else { exit(2) }
        let flags: CGEventFlags = character != base ? .maskShift : []
        down.flags = flags
        up.flags = flags
        deliver(down, up)
    }
case "drag" where args.count == 6:
    let start = windowPoint(args[2], args[3])
    let end = windowPoint(args[4], args[5])
    func postMouse(_ type: CGEventType, _ point: CGPoint) {
        guard let event = CGEvent(mouseEventSource: source, mouseType: type,
                                  mouseCursorPosition: point, mouseButton: .left) else { exit(5) }
        event.post(tap: .cgSessionEventTap)
        Thread.sleep(forTimeInterval: 0.035)
    }
    postMouse(.mouseMoved, start)
    postMouse(.leftMouseDown, start)
    for step in 1...24 {
        let fraction = CGFloat(step) / 24
        postMouse(.leftMouseDragged, CGPoint(x: start.x + (end.x - start.x) * fraction,
                                             y: start.y + (end.y - start.y) * fraction))
    }
    postMouse(.leftMouseUp, end)
case "click" where args.count == 4:
    let point = windowPoint(args[2], args[3])
    deliver(CGEvent(mouseEventSource: source, mouseType: .leftMouseDown,
                    mouseCursorPosition: point, mouseButton: .left),
            CGEvent(mouseEventSource: source, mouseType: .leftMouseUp,
                    mouseCursorPosition: point, mouseButton: .left))
default:
    exit(2)
}
