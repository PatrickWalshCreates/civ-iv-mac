// SPDX-License-Identifier: GPL-3.0-or-later
// window <pid> shown: succeeds if the program has a window of a game's size on the screen. window <pid> quit: asks it to quit, as the Dock does.
import AppKit
let a = CommandLine.arguments, pid = Int(a[1])!
if a[2] == "quit" {
    let sent = NSRunningApplication(processIdentifier: Int32(pid))?.terminate() ?? false
    RunLoop.current.run(until: Date() + 0.3); exit(sent ? 0 : 1)
}
let all = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] ?? []
exit(all.contains { $0["kCGWindowOwnerPID"] as? Int == pid && (($0["kCGWindowBounds"] as? [String: Any])?["Height"] as? Double ?? 0) > 500 } ? 0 : 1)
