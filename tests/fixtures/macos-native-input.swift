import AppKit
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
guard app.isActive, NSWorkspace.shared.frontmostApplication?.processIdentifier == pid else {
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

switch args[1] {
case "focus" where args.count == 2:
    print(windowId.uint32Value)
case "enter" where args.count == 2:
    deliver(CGEvent(keyboardEventSource: source, virtualKey: 36, keyDown: true),
            CGEvent(keyboardEventSource: source, virtualKey: 36, keyDown: false))
case "new-tab", "address":
    guard args.count == 2 else { exit(2) }
    let code: CGKeyCode = args[1] == "new-tab" ? 17 : 37
    let down = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: true)
    let up = CGEvent(keyboardEventSource: source, virtualKey: code, keyDown: false)
    down?.flags = .maskCommand
    up?.flags = .maskCommand
    deliver(down, up)
case "type" where args.count == 3:
    let text = args[2]
    let allowed = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789 ._:/?&=-")
    guard !text.isEmpty, text.utf16.count <= 256,
          text.unicodeScalars.allSatisfy({ allowed.contains($0) }) else { exit(2) }
    for var unit in text.utf16 {
        guard app.isActive, let down = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: true),
              let up = CGEvent(keyboardEventSource: source, virtualKey: 0, keyDown: false) else { exit(5) }
        down.keyboardSetUnicodeString(stringLength: 1, unicodeString: &unit)
        up.keyboardSetUnicodeString(stringLength: 1, unicodeString: &unit)
        deliver(down, up)
    }
case "click" where args.count == 4:
    guard let x = Int(args[2]), let y = Int(args[3]),
          let frame = window[kCGWindowBounds as String] as? [String: NSNumber],
          let left = frame["X"], let top = frame["Y"],
          let width = frame["Width"], let height = frame["Height"],
          x >= 0, y >= 0, x < width.intValue, y < height.intValue else { exit(2) }
    let point = CGPoint(x: left.doubleValue + Double(x), y: top.doubleValue + Double(y))
    deliver(CGEvent(mouseEventSource: source, mouseType: .leftMouseDown,
                    mouseCursorPosition: point, mouseButton: .left),
            CGEvent(mouseEventSource: source, mouseType: .leftMouseUp,
                    mouseCursorPosition: point, mouseButton: .left))
default:
    exit(2)
}
