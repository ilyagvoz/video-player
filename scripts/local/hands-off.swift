// A notice on the owner's screen while tests drive the mouse and keyboard
// (scripts/local/test.sh starts it on a Mac, before the tests that open
// windows, and ends it after them). It never takes the focus or a click: a
// test window must stay the one in front, and a click goes through to what
// is under the notice. It ends by itself when the script that started it
// does.
//
//   swiftc -O -o hands-off scripts/local/hands-off.swift
//   hands-off "Tests are using the mouse and keyboard: please don't touch them"
import AppKit

let text = CommandLine.arguments.count > 1
    ? CommandLine.arguments[1]
    : "Tests are using the mouse and keyboard: please don't touch them until this goes"
let starter = getppid()

let app = NSApplication.shared
app.setActivationPolicy(.prohibited)   // no Dock icon, never the app in front: it must not take that from a test

let label = NSTextField(labelWithString: "✋  " + text)
label.font = NSFont.systemFont(ofSize: 15, weight: .semibold)
label.textColor = .white
label.lineBreakMode = .byWordWrapping
label.maximumNumberOfLines = 2
label.preferredMaxLayoutWidth = 520
let size = label.fittingSize

let panel = NSPanel(contentRect: NSRect(x: 0, y: 0, width: size.width + 32, height: size.height + 20),
                    styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
panel.level = .screenSaver               // above full-screen test windows too
panel.collectionBehavior = [.canJoinAllSpaces, .fullScreenAuxiliary, .stationary, .ignoresCycle]
panel.ignoresMouseEvents = true
panel.hidesOnDeactivate = false
panel.isOpaque = false
panel.backgroundColor = .clear
panel.hasShadow = true

let box = NSView(frame: panel.contentLayoutRect)
box.wantsLayer = true
box.layer?.backgroundColor = NSColor(calibratedRed: 0.75, green: 0.15, blue: 0.1, alpha: 0.92).cgColor
box.layer?.cornerRadius = 10
label.frame = NSRect(x: 16, y: 10, width: size.width, height: size.height)
box.addSubview(label)
panel.contentView = box

// Bottom left of the main screen, above the Dock: out of the way of the
// test windows' middles, which the tests read.
if let screen = NSScreen.main {
    let free = screen.visibleFrame
    panel.setFrameOrigin(NSPoint(x: free.minX + 16, y: free.minY + 16))
}
panel.orderFrontRegardless()

// Gone with the script that started it, however that ends.
Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { _ in
    if getppid() != starter || kill(starter, 0) != 0 { exit(0) }
}
signal(SIGTERM) { _ in exit(0) }
signal(SIGINT) { _ in exit(0) }
app.run()
