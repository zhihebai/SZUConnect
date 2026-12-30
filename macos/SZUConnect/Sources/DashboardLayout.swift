#if os(macOS)
import AppKit
import SwiftUI

enum DashboardLayout {
    static let minimumWindowSize = NSSize(width: 300, height: 144)
    static let defaultWindowSize = NSSize(width: 300, height: 163)
    static let splitWidth: CGFloat = 560
    static let expandedWidth: CGFloat = 680
    static let detachDistance: CGFloat = 18
    static let titlebarInset: CGFloat = 22
    static let listLimit: CGFloat = 264

    static func fit(width: CGFloat, height: CGFloat, top: NSPoint, visible: NSRect) -> NSRect {
        let w = min(max(width, minimumWindowSize.width), visible.width)
        let h = min(max(1, height), visible.height)
        return NSRect(x: min(max(top.x, visible.minX), visible.maxX - w).rounded(),
                      y: max(min(top.y, visible.maxY) - h, visible.minY).rounded(), width: w, height: h)
    }
}

/// Only the current scroll view can update a page's bookmark.
@MainActor
final class DashboardScrollPosition {
    let followsEnd: Bool
    init(followsEnd: Bool = false) { self.followsEnd = followsEnd }
    private(set) var offset: CGFloat = 0
    private(set) var atEnd = false
    private weak var owner: NSView?

    func reset() { offset = 0; atEnd = false }
    func attach(_ view: NSView) { owner = view }
    func record(_ y: CGFloat, limit: CGFloat, from view: NSView) {
        guard owner === view, y.isFinite, limit.isFinite else { return }
        offset = max(0, min(y, limit))
        atEnd = followsEnd && offset > 0 && offset >= limit - 1
    }
}

struct DashboardScrollMarker: NSViewRepresentable {
    let position: DashboardScrollPosition
    func makeNSView(context: Context) -> Marker { Marker() }
    func updateNSView(_ view: Marker, context: Context) { view.bind(position) }
    static func dismantleNSView(_ view: Marker, coordinator: ()) { view.detach() }

    final class Marker: NSView {
        private weak var position: DashboardScrollPosition?
        private weak var clip: NSClipView?
        private var restoring = false

        func bind(_ value: DashboardScrollPosition) {
            guard position !== value else { return }
            detach()
            position = value
            connect()
        }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if window == nil { detach() } else { connect() }
        }
        func detach() {
            NotificationCenter.default.removeObserver(self)
            clip = nil
        }
        private func connect() {
            guard window != nil, let position, let viewport = enclosingScrollView?.contentView,
                  viewport !== clip else { return }
            position.attach(self)
            clip = viewport
            restoring = position.offset > 0
            viewport.postsBoundsChangedNotifications = true
            NotificationCenter.default.addObserver(self, selector: #selector(scrolled),
                name: NSView.boundsDidChangeNotification, object: viewport)
            guard restoring else { return }
            DispatchQueue.main.async { [weak self, weak viewport, weak position] in
                guard let self, let viewport, let position, self.position === position,
                      self.clip === viewport else { return }
                defer { self.restoring = false }
                guard position.offset > 0, let document = viewport.documentView else { return }
                document.layoutSubtreeIfNeeded()
                let start = -viewport.contentInsets.top
                let end = max(start, document.bounds.height - viewport.bounds.height + viewport.contentInsets.bottom)
                let target = position.atEnd ? end : min(start + position.offset, end)
                viewport.scroll(to: NSPoint(x: viewport.bounds.minX, y: target))
                viewport.enclosingScrollView?.reflectScrolledClipView(viewport)
                // The last row's final height is available only after it scrolls into view.
                guard position.atEnd else { return }
                DispatchQueue.main.async { [weak self, weak viewport, weak position] in
                    guard let self, let viewport, let position, self.position === position, position.atEnd,
                          self.clip === viewport, let document = viewport.documentView else { return }
                    document.layoutSubtreeIfNeeded()
                    let limit = document.bounds.height - viewport.bounds.height + viewport.contentInsets.bottom
                    guard abs(viewport.bounds.minY - target) < 1, limit > target else { return }
                    viewport.scroll(to: NSPoint(x: viewport.bounds.minX, y: limit))
                    viewport.enclosingScrollView?.reflectScrolledClipView(viewport)
                }
            }
        }
        @objc private func scrolled() {
            guard !restoring, let clip, let document = clip.documentView, clip.bounds.height > 0 else { return }
            let limit = document.bounds.height - clip.bounds.height + clip.contentInsets.bottom
            position?.record(clip.bounds.minY + clip.contentInsets.top, limit: limit + clip.contentInsets.top, from: self)
        }
    }
}
#endif
