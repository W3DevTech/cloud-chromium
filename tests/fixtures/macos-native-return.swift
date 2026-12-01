import AppKit
import CoreGraphics
import Foundation

// The hosted input check targets only the test browser's foreground process.
guard CommandLine.arguments.count == 2, let pid = Int32(CommandLine.arguments[1]), pid > 1,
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
guard let source = CGEventSource(stateID: .combinedSessionState),
      let down = CGEvent(keyboardEventSource: source, virtualKey: 36, keyDown: true),
      let up = CGEvent(keyboardEventSource: source, virtualKey: 36, keyDown: false) else {
    exit(5)
}
down.post(tap: .cgSessionEventTap)
Thread.sleep(forTimeInterval: 0.05)
up.post(tap: .cgSessionEventTap)
