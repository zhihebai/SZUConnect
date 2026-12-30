import AppKit
import SwiftUI

@MainActor
private final class LayoutPageState: ObservableObject {
    @Published var expanded = false
}

private struct LayoutTestPage: View {
    @ObservedObject var state: LayoutPageState

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 16) {
                ForEach(0..<(state.expanded ? 40 : 2), id: \.self) { index in
                    Text("Test row \(index): " + String(repeating: "wrappable sample text ", count: state.expanded ? 8 : 1))
                }
            }.padding(24).frame(maxWidth: .infinity, alignment: .leading)
        }
        .frame(idealWidth: state.expanded ? 1100 : 720, idealHeight: state.expanded ? 1100 : 680)
    }
}

@main
@MainActor
struct DashboardWindowLayoutTests {
    static func main() {
        let application = NSApplication.shared
        application.setActivationPolicy(.accessory)
        application.finishLaunching()
        var count = 0
        func expect(_ condition: Bool, _ message: String) {
            precondition(condition, message)
            count += 1
            print("PASS: " + message)
            fflush(stdout)
        }
        func settle(_ window: NSWindow) {
            for _ in 0..<4 {
                window.contentView?.layoutSubtreeIfNeeded()
                RunLoop.current.run(until: Date(timeIntervalSinceNow: 0.04))
            }
            expect(!window.isVisible, "Test window remains hidden")
        }
        func evidence(_ label: String, _ window: NSWindow) {
            print("SIZE \(label): frame=\(NSStringFromRect(window.frame)) minimum=\(NSStringFromSize(window.minSize)) toolbarItems=\(window.toolbar?.visibleItems?.count ?? 0)")
            fflush(stdout)
        }
        let state = LayoutPageState()
        let window = NSWindow(contentRect: NSRect(x: 200, y: 200, width: 720, height: 680),
                              styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                              backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.titleVisibility = .hidden
        window.tabbingMode = .disallowed
        window.minSize = NSSize(width: DashboardLayout.minimumWindowSize.width, height: 132)
        // Detached panels let the controller size the window, independent of SwiftUI's ideal size.
        func install<Content: View>(_ view: Content) -> NSHostingView<Content> {
            let host = NSHostingView(rootView: view)
            host.sizingOptions = []
            host.frame = NSRect(origin: .zero, size: window.frame.size)
            host.autoresizingMask = [.width, .height]
            let background = NSVisualEffectView(frame: host.frame)
            background.material = .windowBackground
            background.blendingMode = .behindWindow
            background.state = .active
            background.addSubview(host)
            window.contentView = background
            return host
        }
        _ = install(LayoutTestPage(state: state))
        settle(window)
        evidence("initial", window)
        expect(window.minSize.width == 300 && window.minSize.height == 132, "Native minimum survives initial SwiftUI layout")
        expect(window.toolbar == nil, "Floating panel never depends on toolbar overflow")
        let narrow = DashboardLayout.fit(width: 210, height: 310, top: NSPoint(x: 200, y: 510),
                                         visible: NSRect(x: 0, y: 0, width: 1024, height: 768))
        window.setFrame(narrow, display: false)
        settle(window)
        expect(window.frame.width == 300, "A narrow panel request retains the 300 point content width")
        let usable = window.screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1024, height: 768)
        let userFrame = DashboardLayout.fit(width: 420, height: 450,
            top: NSPoint(x: usable.minX + 30, y: usable.maxY - 60), visible: usable)
        window.setFrame(userFrame, display: false)
        state.expanded = true
        settle(window)
        expect(window.frame == userFrame, "Expanding content leaves the detached window at its requested size")
        let other = NSRect(x: -1920, y: -220, width: 1920, height: 1010)
        for width: CGFloat in [180, 300, 559, 560, 680, 2400] {
            for height: CGFloat in [141, 310, 581, 1500] {
                for origin in [NSPoint(x: -2500, y: 60), NSPoint(x: -200, y: 900), NSPoint(x: -1020, y: -110)] {
                    let frame = DashboardLayout.fit(width: width, height: height, top: origin, visible: other)
                    expect(other.contains(frame) && frame.width == min(other.width, max(300, width)) &&
                           frame.height == min(other.height, height), "Expansion stays reachable on a negative-coordinate display")
                }
            }
        }
        let preferred = DashboardLayout.fit(width: 300, height: 430, top: NSPoint(x: 10, y: 660), visible: NSRect(x: 0, y: 0, width: 1024, height: 760))
        expect(preferred.minX == 10 && preferred.maxY == 660, "The status item stays aligned while content expands")
        expect(DashboardLayout.splitWidth == 560 && DashboardLayout.expandedWidth == 680 && DashboardLayout.detachDistance == 18,
               "The split, zoom and drag thresholds are independent")
        let removedDisplay = NSPoint(x: usable.maxX + 2000, y: usable.maxY - 60)
        for width in [userFrame.width, usable.width + 200] {
            let frame = DashboardLayout.fit(width: width, height: 420, top: removedDisplay, visible: usable)
            window.setFrame(frame, display: false)
            settle(window)
            evidence("removed-display", window)
            expect(usable.contains(window.frame), "A removed display cannot leave the panel off screen")
            expect(window.frame.width == min(width, usable.width), "Only oversized panels shrink to fit")
            expect(window.toolbar == nil, "Resizing does not recreate navigation")
        }
        window.setFrame(userFrame, display: false)
        settle(window)
        expect(window.frame == userFrame, "The original size and position remain usable")
        // A new tab or window may replace the scroll view entirely.
        let marker = NSView()
        let position = DashboardScrollPosition(followsEnd: true)
        position.attach(marker)
        position.record(520, limit: 500, from: marker)
        expect(position.atEnd && position.offset == 500, "A bounce past the last item preserves the bottom anchor")
        position.record(450, limit: 500, from: marker)
        expect(!position.atEnd && position.offset == 450, "Scrolling away cancels the bottom anchor")
        position.record(0, limit: 0, from: marker)
        expect(!position.atEnd, "An unscrollable pane does not pin the end")
        position.record(500, limit: 500, from: marker)
        position.reset()
        expect(!position.atEnd && position.offset == 0, "Reset clears both parts of the bookmark")
        let first = DashboardScrollPosition()
        let second = DashboardScrollPosition()
        func mount(_ bookmark: DashboardScrollPosition, height: CGFloat = 1900) -> NSScrollView {
            let page = ScrollView {
                Rectangle().frame(height: height)
                    .background { DashboardScrollMarker(position: bookmark) }
            }
            let host = install(page)
            settle(window)
            func find(_ view: NSView) -> NSScrollView? {
                if let scroll = view as? NSScrollView { return scroll }
                for child in view.subviews { if let match = find(child) { return match } }
                return nil
            }
            guard let scroll = find(host) else { preconditionFailure("Expected a native scroll view") }
            return scroll
        }
        func offset(_ scroll: NSScrollView) -> CGFloat {
            scroll.contentView.bounds.minY + scroll.contentInsets.top
        }
        let left = mount(first)
        left.contentView.scroll(to: NSPoint(x: 0, y: 245))
        settle(window)
        expect(abs(first.offset - 245 - left.contentInsets.top) <= 1, "Record scroll movement without redrawing SwiftUI")
        let right = mount(second)
        expect(abs(offset(right)) <= 1, "New pages start at the beginning")
        right.contentView.scroll(to: NSPoint(x: 0, y: 602))
        settle(window)
        expect(abs(second.offset - 602 - right.contentInsets.top) <= 1, "Record a second page independently")
        let returned = mount(first)
        expect(abs(returned.contentView.bounds.minY - 245) <= 1, "Restore the original reading position")
        left.contentView.scroll(to: NSPoint(x: 0, y: 480))
        settle(window)
        expect(abs(first.offset - 245 - returned.contentInsets.top) <= 1, "A retired view cannot overwrite the new position")
        let short = mount(second, height: 800)
        let end = max(0, (short.documentView?.bounds.height ?? 0) - short.contentView.bounds.height)
        expect(abs(short.contentView.bounds.minY - end) <= 1, "Bound the offset to the new content height")
        first.reset()
        expect(abs(offset(mount(first))) <= 1, "An explicit destination supersedes a saved position")
        print("Dashboard window layout: \(count) passed")
    }
}
