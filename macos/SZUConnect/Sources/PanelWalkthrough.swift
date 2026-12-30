#if os(macOS)
import AppKit
import SwiftUI

/// Each stop points at an existing view. The only automatic actions are navigation.
enum WalkStop: String, CaseIterable {
    case menu, signal, automatic, more, link, campus, internet, history, account, wifi, probe, general

    var pane: PreferencePane? {
        switch self {
        case .account, .wifi: .account
        case .probe: .probe
        case .general: .general
        default: nil
        }
    }
    var station: PanelStation? { PanelStation(rawValue: rawValue) }
    var index: Int { Self.allCases.firstIndex(of: self)! }
    var title: String { text(rawValue) }
    func text(_ suffix: String) -> String { SharedCopy.t("workspace.walkthrough." + suffix) }
    var advance: String {
        switch self {
        case .menu: text("open")
        case .more: text("nextDetails")
        case .internet: text("nextHistory")
        case .history: text("nextSettings")
        case .general: SharedCopy.t("action.done")
        default: SharedCopy.t("action.next")
        }
    }

    static func firstLaunch(defaults: UserDefaults?, returning: Bool) -> Bool {
        guard let defaults, !defaults.bool(forKey: "offeredAccount") else { return false }
        return TutorialState.shouldPresentAutomatically(defaults: defaults, legacy: returning)
    }
}

extension PreferencePane {
    var guideStop: WalkStop {
        switch self {
        case .account: .account
        case .probe: .probe
        case .general: .general
        }
    }
}

extension View {
    /// Only the current target mounts a marker. No layout polling while idle.
    @MainActor func annotate(_ stop: WalkStop, _ session: PanelSession) -> some View {
        background {
            if session.walkthrough.step == stop {
                WalkMarker(guide: session.walkthrough, stop: stop)
                    .allowsHitTesting(false).accessibilityHidden(true)
            }
        }
    }
}

private struct WalkMarker: NSViewRepresentable {
    let guide: PanelWalkthrough
    let stop: WalkStop
    final class Marker: NSView {
        weak var guide: PanelWalkthrough?
        var stop: WalkStop?
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if window != nil, let stop { guide?.attach(self, at: stop) }
        }
        override func setFrameOrigin(_ origin: NSPoint) {
            super.setFrameOrigin(origin)
            guide?.invalidatePosition()
        }
        override func setFrameSize(_ newSize: NSSize) {
            super.setFrameSize(newSize)
            guide?.invalidatePosition()
        }
    }
    func makeNSView(context: Context) -> Marker { Marker() }
    func updateNSView(_ view: Marker, context: Context) {
        view.guide = guide
        view.stop = stop
        if view.window != nil { guide.attach(view, at: stop) }
    }
}

/// Coordinates are AppKit screen points. Leave the active control and the rest
/// of its window clear. Prefer the closer edge, with a vertical fallback.
struct WalkPlacement {
    var frame: CGRect
    let tip: CGPoint
    var joint: CGPoint
    let vertical: Bool
    var detour: CGFloat = 0

    init(target: CGRect, parent: CGRect?, visible: CGRect, size: CGSize, stop: WalkStop? = nil) {
        let safe = visible.insetBy(dx: 10, dy: 10)
        let w = min(size.width, safe.width), h = min(size.height, safe.height)
        let box = parent ?? target
        let gap: CGFloat = 32
        func fit(_ x: CGFloat, _ lo: CGFloat, _ hi: CGFloat) -> CGFloat { min(max(x, lo), hi) }
        let left = box.minX - safe.minX >= w + gap
        let right = safe.maxX - box.maxX >= w + gap
        if parent != nil && (left || right) {
            let before = left && (!right || target.midX <= box.midX)
            let x = before ? box.minX - gap - w : box.maxX + gap
            let y = fit(target.midY - h + 32, safe.minY, safe.maxY - h)
            frame = CGRect(x: x.rounded(), y: y.rounded(), width: w, height: h)
            let end = before ? target.minX - 5 : target.maxX + 5
            tip = CGPoint(x: end, y: target.midY)
            joint = CGPoint(x: before ? frame.maxX : frame.minX, y: fit(tip.y, frame.minY + 22, frame.maxY - 22))
            vertical = false
            // The other end of a toolbar may contain buttons. Travel through
            // the gap under them, never across their labels.
            if (stop == .automatic || stop == .history || stop == .more),
               abs(tip.x - joint.x) > gap + 42 {
                detour = stop == .more && tip.y + 21 < safe.maxY ? 21 : -21
            }
        } else {
            let below = parent == nil || box.minY - safe.minY >= h + gap ||
                (safe.maxY - box.maxY < h + gap && target.midY >= safe.midY)
            let x = fit(target.midX - w / 2, safe.minX, safe.maxX - w)
            let y = fit(below ? box.minY - gap - h : box.maxY + gap, safe.minY, safe.maxY - h)
            frame = CGRect(x: x.rounded(), y: y.rounded(), width: w, height: h)
            tip = CGPoint(x: target.midX, y: below ? target.minY - 4 : target.maxY + 4)
            joint = CGPoint(x: fit(tip.x, frame.minX + 22, frame.maxX - 22), y: below ? frame.maxY : frame.minY)
            vertical = true
        }
    }
}

private final class WalkWindow: NSPanel {
    var standalone = false
    override var canBecomeKey: Bool { standalone }
    override var canBecomeMain: Bool { false }

    init(_ name: String) {
        super.init(contentRect: .zero, styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
        isReleasedWhenClosed = false
        isOpaque = false
        backgroundColor = .clear
        animationBehavior = .none
        identifier = NSUserInterfaceItemIdentifier("SZUConnect.guide." + name)
        hidesOnDeactivate = false
        isExcludedFromWindowsMenu = true
        collectionBehavior = [.transient, .moveToActiveSpace, .fullScreenAuxiliary]
    }
}

private final class WalkConnector: NSView {
    private let line = CAShapeLayer(), dot = CAShapeLayer()
    override init(frame: NSRect) {
        super.init(frame: frame)
        wantsLayer = true
        layer?.addSublayer(line)
        layer?.addSublayer(dot)
        line.lineWidth = 1.6
        line.lineCap = .round
        line.fillColor = nil
        line.shadowRadius = 1
        line.shadowOpacity = 0.22
        line.shadowOffset = .zero
        dot.lineWidth = 1.5
    }
    required init?(coder: NSCoder) { fatalError() }

    func draw(_ p: WalkPlacement, animate: Bool) {
        guard let window else { return }
        let via = p.tip.y + p.detour
        let bottom = min(p.tip.y, p.joint.y, via)
        let rect = CGRect(x: min(p.tip.x, p.joint.x), y: bottom,
                          width: abs(p.tip.x - p.joint.x), height: max(p.tip.y, p.joint.y, via) - bottom)
            .insetBy(dx: -7, dy: -7).integral
        if window.frame != rect { window.setFrame(rect, display: true) }
        func local(_ pt: CGPoint) -> CGPoint { CGPoint(x: pt.x - rect.minX, y: pt.y - rect.minY) }
        let a = local(p.tip), b = local(p.joint)
        let dx = p.vertical ? 0 : (b.x - a.x) * 0.58, dy = p.vertical ? (b.y - a.y) * 0.58 : 0
        let path = CGMutablePath()
        path.move(to: a)
        if p.detour == 0 {
            path.addCurve(to: b, control1: CGPoint(x: a.x + dx, y: a.y + dy), control2: CGPoint(x: b.x - dx, y: b.y - dy))
        } else {
            let stride: CGFloat = b.x > a.x ? 14 : -14
            let y = a.y + p.detour
            path.addQuadCurve(to: CGPoint(x: a.x + stride, y: y), control: CGPoint(x: a.x, y: y))
            path.addLine(to: CGPoint(x: b.x - 2 * stride, y: y))
            path.addCurve(to: b, control1: CGPoint(x: b.x - stride, y: y), control2: CGPoint(x: b.x - stride, y: b.y))
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        line.path = path
        dot.path = CGPath(ellipseIn: CGRect(x: a.x - 3.5, y: a.y - 3.5, width: 7, height: 7), transform: nil)
        effectiveAppearance.performAsCurrentDrawingAppearance {
            line.strokeColor = NSColor.controlAccentColor.cgColor
            dot.fillColor = line.strokeColor
            dot.strokeColor = NSColor.windowBackgroundColor.cgColor
        }
        CATransaction.commit()
        if animate {
            let trace = CABasicAnimation(keyPath: "strokeEnd")
            trace.fromValue = 0
            trace.toValue = 1
            trace.duration = 0.27
            trace.timingFunction = CAMediaTimingFunction(controlPoints: 0.32, 0.72, 0, 1)
            line.add(trace, forKey: "trace")
        }
    }
}

private final class WalkHost: NSHostingView<WalkCard> {
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
}

private struct WalkCard: View {
    let step: WalkStop
    let detail: String
    let action: (Int) -> Void
    private var palette = PanelPalette()
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @ScaledMetric private var scale: CGFloat = 1

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack(spacing: 10) {
                Text(step.title).panelFont(15, weight: .semibold)
                    .accessibilityAddTraits(.isHeader).fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 0)
                Text("\(step.index + 1) / \(WalkStop.allCases.count)").monospacedDigit()
                    .panelFont(11).foregroundStyle(Color.panelMuted).fixedSize()
                    .accessibilityLabel(SharedCopy.f("workspace.walkthrough.step",
                        ["current": String(step.index + 1), "total": String(WalkStop.allCases.count)]))
            }
            Text(detail).panelFont(13).lineSpacing(3).foregroundStyle(Color.panelMuted)
                .fixedSize(horizontal: false, vertical: true)
            if step == .menu {
                VStack(alignment: .leading, spacing: 6) {
                    ForEach(PanelWalkthrough.symbols, id: \.0) { symbol, key in
                        HStack(spacing: 10) {
                            Group {
                                if symbol == .active && !reduceMotion {
                                    TimelineView(.animation(minimumInterval: 1 / 30)) { tick in
                                        let frame = PanelWave.index(at: tick.date.timeIntervalSinceReferenceDate)
                                        Image(nsImage: PanelController.waveFrames[frame]).renderingMode(.template).resizable()
                                    }
                                } else {
                                    Image(nsImage: PanelController.icon(symbol)).renderingMode(.template).resizable()
                                }
                            }.frame(width: 22 * scale, height: 16 * scale).accessibilityHidden(true)
                            Text(step.text(key)).panelFont(12)
                        }
                    }
                }.padding(.vertical, 3)
            }
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 8) { actions }
                VStack(alignment: .trailing, spacing: 6) { actions }
            }.padding(.top, 4)
        }
        .foregroundStyle(Color.panelInk)
        .padding(16)
        .frame(width: min(366, max(276, 256 * scale)))
        .fixedSize(horizontal: false, vertical: true)
        .background(palette.dark ? Color.token("panelSolid") : Color.white, in: RoundedRectangle(cornerRadius: 15, style: .continuous))
        .overlay(RoundedRectangle(cornerRadius: 15, style: .continuous).strokeBorder(Color.panelHair, lineWidth: 0.7))
    }
    @ViewBuilder private var actions: some View {
        if step != .general {
            Button(SharedCopy.t("action.skip")) { action(0) }.buttonStyle(.plain)
                .foregroundStyle(Color.panelMuted).panelFont(12).frame(minHeight: 24).fixedSize()
                .accessibilityIdentifier("walk.skip")
        }
        Spacer(minLength: 0)
        if step != .menu {
            Button(SharedCopy.t("action.back")) { action(-1) }
                .buttonStyle(PanelButtonStyle(large: true)).fixedSize().accessibilityIdentifier("walk.back")
        }
        Button(step.advance) { action(1) }
            .buttonStyle(PanelButtonStyle(prominent: true, large: true)).fixedSize().accessibilityIdentifier("walk.next")
    }
}

/// The connector is a separate, click-through panel. The note never takes the
/// keyboard from a form or the transient status window it is describing.
@MainActor @Observable final class PanelWalkthrough {
    static let symbols: [(LinkPresentation.Symbol, String)] = [
        (.connected, "connected"), (.active, "active"), (.unknown, "unknown"),
        (.cut, "cut"), (.disconnected, "disconnected")
    ]
    private(set) var step: WalkStop?
    @ObservationIgnored private weak var session: PanelSession?
    @ObservationIgnored private weak var marker: NSView?
    @ObservationIgnored private weak var parent: NSWindow?
    @ObservationIgnored private var note: WalkWindow?
    @ObservationIgnored private var wire: WalkWindow?
    @ObservationIgnored private var scheduled = false
    @ObservationIgnored private var scrollToTarget = false
    @ObservationIgnored private var initial = false
    @ObservationIgnored private var moving = false
    @ObservationIgnored private var rendered: WalkStop?
    @ObservationIgnored private var caption = ""
    @ObservationIgnored private var original: (PanelSection?, PanelStation?, PreferencePane)?
    @ObservationIgnored private let clock = PanelFrameClock()
    @ObservationIgnored private var outside: Any?
    @ObservationIgnored private var watch: NSObjectProtocol?
    @ObservationIgnored private var slide: (from: CGFloat, start: TimeInterval)?
    @ObservationIgnored private var clipWatch: NSObjectProtocol?

    init(_ session: PanelSession) { self.session = session }

    var active: Bool { step != nil }
    func owns(_ window: NSWindow?) -> Bool { window != nil && (window === note || window === wire) }

    func start(initial: Bool = false) {
        guard let session, session.owner != nil, !session.model.isMaintaining else { return }
        if active {
            guard !initial else { return }
            finish()
        }
        self.initial = initial
        original = (session.lower, session.station, session.preferences.tab)
        if session.form != nil {
            visit(.automatic)
        } else {
            visit(.menu)
        }
    }

    func navigate(_ delta: Int) {
        guard let step, !moving, let session, let owner = session.owner,
              !session.model.isMaintaining, NSApp.modalWindow == nil, parent?.attachedSheet == nil else { return }
        if delta == 0 || step == .general && delta > 0 {
            let show = initial && step == .menu
            finish(completed: delta != 0)
            if show { owner.present() }
            return
        }
        let next = step.index + delta
        guard WalkStop.allCases.indices.contains(next) else { return }
        visit(WalkStop.allCases[next])
    }

    func finish(completed: Bool = false) {
        guard active, let session else { return }
        let started = initial
        initial = false
        step = nil
        detach()
        marker = nil
        note = nil
        wire = nil
        rendered = nil
        if let clipWatch { NotificationCenter.default.removeObserver(clipWatch); self.clipWatch = nil }
        if let (section, station, tab) = original {
            if session.form == nil { session.lower = section; session.station = station }
            if !completed && !started && session.preferences.renaming == nil { session.preferences.tab = tab }
        }
        original = nil
        if started || completed {
            TutorialState.setStatus(completed ? .completed : .skipped, session.model.userInterfaceDefaults)
        }
        if started && session.visible && session.lower == nil { session.maybeOfferAccount() }
    }

    private func visit(_ target: WalkStop) {
        guard let session, let owner = session.owner, !moving else { return }
        moving = true
        defer { moving = false }
        if session.form != nil && target != .automatic {
            guard session.form == .setup else { finish(); return }
            // Both editors share the draft. Navigation conceals it without
            // saving credentials or recording an explicit account dismissal.
            session.hideForm(markOffered: false)
        }
        let previous = step
        marker = nil
        scrollToTarget = true
        step = target
        if target == .menu {
            detach()
            owner.hideForWalkthrough()
            showMenu()
            return
        }
        if let pane = target.pane {
            if owner.utilities[.preferences] !== parent { detach() }
            owner.openPreferences(pane)
        } else {
            if let station = target.station {
                session.lower = .details
                session.station = station
            } else {
                session.lower = target == .history ? .history : nil
            }
            if owner.window !== parent || previous == .menu { detach() }
            if !session.visible || previous?.pane != nil || previous == .menu {
                owner.present(refresh: initial && previous == .menu)
            }
        }
        invalidatePosition()
    }

    /// Following the user through a real menu or tab never replays its action.
    func follow(_ target: WalkStop) {
        guard active, !moving, step != target else { return }
        marker = nil
        scrollToTarget = true
        step = target
        invalidatePosition()
    }
    func close(_ window: NSWindow) {
        guard !moving, step != .menu, let owner = session?.owner,
              window === (step?.pane != nil ? owner.utilities[.preferences] : owner.window) else { return }
        finish()
    }
    func attach(_ view: NSView, at stop: WalkStop) {
        guard step == stop else { return }
        if marker !== view {
            if let clipWatch { NotificationCenter.default.removeObserver(clipWatch); self.clipWatch = nil }
            if let clip = view.enclosingScrollView?.contentView {
                clipWatch = NotificationCenter.default.addObserver(forName: NSView.boundsDidChangeNotification, object: clip, queue: .main) { [weak self] _ in
                    MainActor.assumeIsolated { self?.invalidatePosition() }
                }
            }
        }
        marker = view
        invalidatePosition()
    }
    func invalidatePosition() {
        guard active, !scheduled else { return }
        scheduled = true
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            self.scheduled = false
            self.place()
        }
    }
    private func showMenu() {
        place()
        outside = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown]) { [weak self] _ in
            MainActor.assumeIsolated {
                guard let self, self.step == .menu,
                      self.session?.owner?.walkIcon?.contains(NSEvent.mouseLocation) != true else { return }
                self.finish()
            }
        }
        if watch == nil {
            watch = NotificationCenter.default.addObserver(forName: NSApplication.didResignActiveNotification,
                                                          object: nil, queue: .main) { [weak self] _ in
                MainActor.assumeIsolated {
                    if self?.step == .menu { self?.finish() }
                }
            }
        }
    }

    private func detail(_ step: WalkStop, session: PanelSession) -> String {
        switch step {
        case .menu where session.owner?.walkIcon == nil: return step.text("noMenu")
        case .automatic where session.form == .setup: return step.text("setupBody")
        case .automatic where session.reading.paused: return step.text("pausedBody")
        case .automatic where session.model.hasSavedCredentials && !session.enabled: return step.text("offBody")
        case .link, .campus, .internet:
            let wide = session.detached && (session.owner?.window?.frame.width ?? 0) >= DashboardLayout.splitWidth
            return step.text(step.rawValue + (wide ? "Wide" : "Body"))
        case .automatic where session.enabled: return step.text("enabledBody")
        case .wifi where session.model.wifiRecovery.allowedNetworks.isEmpty:
            return step.text(session.addNetworkAction == .allow ? "addCurrent" : "addWifi")
        case .account where session.model.hasSavedCredentials && !session.draft.dirty(session.model): return step.text("savedBody")
        case .history where session.history.searching: return step.text("filterSearch")
        case .history where session.model.health.samples.isEmpty: return step.text("emptyHistory")
        default: return step.text(step.rawValue + "Body")
        }
    }

    private func place() {
        guard let step, let session, let owner = session.owner else { return }
        let host = step == .menu ? nil : step.pane == nil ? owner.window : owner.utilities[.preferences]
        guard let screen = host?.screen ?? owner.walkScreen ?? NSScreen.main else { return }
        let target: CGRect
        if step == .menu {
            target = owner.walkIcon ?? CGRect(x: screen.visibleFrame.midX, y: screen.visibleFrame.maxY, width: 1, height: 1)
        } else {
            guard let host, host.isVisible, !host.isMiniaturized,
                  let marker, marker.window === host, !marker.bounds.isEmpty else { return }
            if scrollToTarget {
                scrollToTarget = false
                marker.scrollToVisible(marker.bounds)
            }
            let area = marker.visibleRect.intersection(marker.bounds)
            guard !area.isEmpty else {
                wire?.orderOut(nil)
                return
            }
            var rect = host.convertToScreen(marker.convert(area, to: nil))
            if step.pane != nil {
                // End in the margin beside the form label. The network list's
                // label is top-aligned even as more rows are added.
                let top = step == .wifi ? max(rect.midY, rect.maxY - 12) : rect.midY
                rect = CGRect(x: host.frame.minX + 48, y: top - 1, width: host.frame.width - 108, height: 2)
            }
            target = rect
        }

        let text = detail(step, session: session)
        let oldFrame = note?.frame
        let changed = rendered != step || text != caption
        if parent !== host { detach() }
        if note == nil {
            let window = WalkWindow("note")
            window.hasShadow = true
            note = window
            let line = WalkWindow("line")
            line.hasShadow = false
            line.ignoresMouseEvents = true
            line.contentView = WalkConnector(frame: .zero)
            wire = line
        }
        guard let note, let wire else { return }
        let appearance = host?.appearance ?? owner.walkAppearance
        if note.appearance !== appearance { note.appearance = appearance }
        if wire.appearance !== appearance { wire.appearance = appearance }
        if changed {
            rendered = step
            caption = text
            let view = WalkCard(step: step, detail: text) { [weak self] delta in
                guard self?.step == step else { return }
                self?.navigate(delta)
            }
            let content = WalkHost(rootView: view)
            let size = content.fittingSize
            content.sizingOptions = []
            note.setContentSize(size)
            content.frame.size = size
            note.contentView = content
            note.title = step.title
            note.setAccessibilityLabel(step.title + "。" + text)
        }
        var placement = WalkPlacement(target: target, parent: host?.frame, visible: screen.visibleFrame, size: note.frame.size, stop: step)
        let reveal = !note.isVisible || changed
        let reduced = PanelWindowMotion.reduced
        if reveal {
            clock.stop()
            slide = nil
            if note.isVisible, !reduced, !placement.vertical, let oldFrame,
               abs(oldFrame.minX - placement.frame.minX) < 1 {
                slide = (oldFrame.maxY, CACurrentMediaTime())
            }
        }
        if let slide, !reduced, !placement.vertical {
            let fraction = PanelCurve.move.value((CACurrentMediaTime() - slide.start) / 0.28)
            let top = placement.frame.maxY
            let y = top + (slide.from - top) * (1 - fraction) - placement.frame.height
            placement.frame.origin.y = max(screen.visibleFrame.minY + 10, y.rounded())
            placement.joint.y = min(placement.frame.maxY - 22, max(placement.frame.minY + 22, placement.tip.y))
        }
        if note.frame != placement.frame { note.setFrame(placement.frame, display: true) }
        if !note.isVisible {
            note.standalone = host == nil
            for window in [wire, note] {
                window.level = host?.level ?? .statusBar
                window.alphaValue = 1
                host?.addChildWindow(window, ordered: .above)
            }
            parent = host
            if host == nil { note.makeKeyAndOrderFront(nil) }
            else { note.orderFront(nil) }
        }
        (wire.contentView as? WalkConnector)?.draw(placement, animate: reveal && !reduced)
        if host == nil && owner.walkIcon == nil { wire.orderOut(nil) }
        else if !wire.isVisible { wire.orderFront(nil) }
        if reveal {
            // Keep the paper opaque as the connector unfurls. Re-read
            // anchors while the underlying window animates to its new size.
            if !reduced {
                let start = CACurrentMediaTime()
                clock.start(in: note) { [weak self] t, _ in
                    guard let self else { return false }
                    let more = !PanelWindowMotion.reduced && t - start < 0.36
                    if !more { self.slide = nil }
                    self.invalidatePosition()
                    return more
                }
            }
            NSAccessibility.post(element: note, notification: .announcementRequested,
                userInfo: [.announcement: note.title + "。" + text, .priority: NSAccessibilityPriorityLevel.medium.rawValue])
        }
    }

    private func detach() {
        if let outside { NSEvent.removeMonitor(outside); self.outside = nil }
        if let watch { NotificationCenter.default.removeObserver(watch); self.watch = nil }
        slide = nil
        clock.stop()
        for window in [note, wire].compactMap({ $0 }) {
            window.parent?.removeChildWindow(window)
            window.orderOut(nil)
        }
        parent = nil
    }
}
#endif
