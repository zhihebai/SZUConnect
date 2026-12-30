#if os(macOS)
import SwiftUI
import AppKit

/// The view only forwards gestures and the engine's presentation. All
/// per-frame work stays inside the line, including when the network changes.
struct LinkLine: View {
    let reading: LinkPresentation
    let history: PanelTimeline?
    let selection: UUID?
    let visible: Bool
    @Binding var scrub: PanelTimeline.Point?
    let canCheck: Bool
    let detailsVisible: Bool
    let activeStation: PanelStation?
    let station: (PanelStation) -> Void
    let activate: () -> Void
    let select: (UUID) -> Void

    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var pull: CGFloat = 0
    @State private var cursor: CGFloat = 0
    @State private var release: UInt = 0
    @State private var releasedPull: CGFloat = 0
    @State private var hoveredGap: UUID?
    @State private var dragging = false

    var body: some View {
        GeometryReader { proxy in
            let width = proxy.size.width
            let gaps = history?.gaps.map { LinkGap(id: $0.id, first: $0.first, last: $0.last) }
            LineSurface(input: LineInput(position: reading.position, tone: reading.tone, lift: reading.lift,
                                         busy: reading.isActive, width: width, resultTime: reading.showsResult ? reading.time : nil,
                                         attachment: reading.attachment, probing: reading.probing, detailsVisible: detailsVisible, activeStation: activeStation,
                                         visible: visible, reduce: reduceMotion,
                                         gaps: gaps, selected: selection, marker: scrub?.fraction,
                                         cursor: cursor, pull: pull, release: release, releasedPull: releasedPull))
                .allowsHitTesting(false)
                .frame(height: 60)
                .frame(height: proxy.size.height, alignment: .top)
                .contentShape(Rectangle())
                .onChange(of: history) { _, _ in resetPointer() }
                .onChange(of: visible) { _, visible in if !visible { resetPointer() } }
                .onChange(of: reduceMotion) { _, reduce in if reduce { pull = 0 } }
                .onContinuousHover { phase in
                    guard !dragging else { return }
                    switch phase {
                    case .active(let point):
                        if let history {
                            inspect(history, at: point, in: proxy.size)
                        } else if !reduceMotion {
                            cursor = point.x
                            pull = LineInput.hover(point.y)
                        }
                    case .ended: resetPointer()
                    }
                }
                .gesture(DragGesture(minimumDistance: 0)
                    .onChanged { value in
                        dragging = true
                        if let history { inspect(history, at: value.location, in: proxy.size) }
                        else if !reduceMotion {
                            cursor = value.location.x
                            pull = LineInput.press(value.translation.height)
                        }
                    }
                    .onEnded { value in
                        guard dragging else { return }
                        if let history {
                            if let gap = history.hit(at: value.location, in: proxy.size)?.gap, gap == hoveredGap {
                                select(gap)
                            }
                        } else if abs(value.translation.height) < 5, abs(value.translation.width) < 5,
                                  let target = LineInput.station(at: value.startLocation, width: width,
                                      position: reading.position, detailsVisible: detailsVisible) {
                            station(target)
                        } else {
                            releasedPull = LineInput.drag(value.translation.height)
                            release &+= 1
                            if canCheck && !reading.isActive { activate() }
                        }
                        resetPointer()
                    })
                .sensoryFeedback(.alignment, trigger: hoveredGap) { _, new in new != nil && !reduceMotion }
        }
        .frame(height: history == nil ? 44 : 51)
        .accessibilityRepresentation {
            if history == nil && canCheck && !reading.isActive {
                Button(description, action: activate)
                    .accessibilityIdentifier("panel.line")
                    .accessibilityHint(SharedCopy.t("action.check"))
            } else {
                Text(description)
                    .accessibilityIdentifier("panel.line")
            }
        }
    }

    private func inspect(_ timeline: PanelTimeline, at location: CGPoint, in size: CGSize) {
        let hit = timeline.hit(at: location, in: size)
        if scrub != hit?.preview { scrub = hit?.preview }
        if hoveredGap != hit?.gap { hoveredGap = hit?.gap }
    }
    private func resetPointer() { pull = 0; scrub = nil; hoveredGap = nil; dragging = false }

    private var description: String {
        if let history { return SharedCopy.f("workspace.panel.historyLabel", ["count": String(history.gaps.count)]) }
        switch reading.position {
        case .connected: return SharedCopy.t("workspace.panel.reachable")
        case .network: return SharedCopy.t("workspace.panel.unsure")
        case .campus: return SharedCopy.t("workspace.panel.unreachable")
        case .disconnected: return SharedCopy.t("workspace.noConnection")
        case .uncertain: return SharedCopy.t("workspace.panel.indeterminate")
        }
    }
}

extension PanelTimeline {
    /// The assist area of a small notch can include a successful check.
    /// Preview the incident that releasing here would open, anchored at its drawn notch.
    func hit(at location: CGPoint, in size: CGSize) -> (preview: Point, gap: UUID?)? {
        guard CGRect(origin: .zero, size: size).contains(location) else { return nil }
        let range = max(0, size.width - 40)
        var closest: Gap?
        var distance = CGFloat.infinity
        for gap in gaps {
            let offset = abs(6 + (gap.first + gap.last) / 2 * range - location.x)
            if offset < distance && offset < max(12, (gap.last - gap.first) * range / 2 + 3) {
                closest = gap
                distance = offset
            }
        }
        if let gap = closest, let first = gap.samples.first {
            return (Point(sample: first, fraction: (gap.first + gap.last) / 2), gap.id)
        }
        guard let point = nearest(to: location.x, width: size.width) else { return nil }
        return (point, nil)
    }
}

struct LinkGap: Equatable {
    let id: UUID
    let first, last: CGFloat
}

struct LineInput: Equatable {
    var position: LinkPresentation.Position
    var tone: LinkPresentation.Tone
    var lift: CGFloat
    var busy: Bool
    var width: CGFloat
    var resultTime: Date?
    var attachment: UInt64 = 0
    var probing = false
    var detailsVisible = false
    var activeStation: PanelStation?
    var visible = true
    var reduce = false
    var gaps: [LinkGap]?
    var selected: UUID?
    var marker: CGFloat?
    var cursor: CGFloat = 0
    var pull: CGFloat = 0
    var release: UInt = 0
    var releasedPull: CGFloat = 0

    static func station(at point: CGPoint, width: CGFloat, position: LinkPresentation.Position,
                        detailsVisible: Bool) -> PanelStation? {
        // Join each visible caption to its dot. A drag still belongs to the line.
        let bottom: CGFloat = position == .connected ? 32 : 44
        guard (8...bottom).contains(point.y), position != .disconnected,
              position != .connected || detailsVisible else { return nil }
        if abs(point.x - 30) <= 12 { return .link }
        if abs(point.x - width / 2) <= 12 && (position != .uncertain || detailsVisible && point.y > 32) {
            return .campus
        }
        if abs(point.x - (width - 22)) <= 12 { return .internet }
        return nil
    }

    static func hover(_ y: CGFloat) -> CGFloat { abs(y - 20) < 24 ? min(4.5, max(-4.5, (y - 20) * 0.3)) : 0 }
    // Give a stationary press some tension, then hand off to the pointer.
    static func press(_ dy: CGFloat) -> CGFloat {
        drag(dy) + 4.5 * max(0, 1 - abs(dy) / 8)
    }
    static func drag(_ dy: CGFloat) -> CGFloat { min(17, max(-17, dy * 0.9)) }
}

struct LinkSpring {
    private(set) var value: CGFloat
    private(set) var speed: CGFloat = 0
    var target: CGFloat
    private let k, damping: CGFloat

    init(_ value: CGFloat, _ k: CGFloat, _ damping: CGFloat) {
        self.value = value
        target = value
        self.k = k
        self.damping = damping
    }
    var live: Bool { abs(target - value) > 0.0015 || abs(speed) > 0.01 }
    mutating func start(at origin: CGFloat) { value = origin; speed = 0 }
    mutating func settle() { start(at: target) }
    mutating func step(_ dt: CGFloat) {
        guard live else { settle(); return }
        for _ in 0..<2 {
            let acceleration = (target - value) * k - speed * damping
            speed += acceleration * dt / 2
            value += speed * dt / 2
        }
        if !live { settle() }
    }
}

/// Physical state survives a change of target. A drag, a network update and
/// a history transition can overlap without resetting the current velocity.
struct LinkMotion {
    private static let endpointCurve = PanelCurve(x1: 0.25, y1: 0.1, x2: 0.25, y2: 1)

    struct Pulse {
        enum Trigger { case touch, sample, contact }
        let strength: CGFloat
        let direction: CGFloat
        let attack: CGFloat
        private(set) var age: CGFloat = 0
        private(set) var waiting: Bool

        init(_ strength: CGFloat, trigger: Trigger, pull: CGFloat = 0) {
            self.strength = strength
            waiting = trigger == .contact
            // A stretched string springs back against the drag. A quick tap
            // has no stored travel, so give it a short visible downstroke.
            let stretched = abs(pull) > 3
            direction = stretched && pull > 0 ? -1 : 1
            switch trigger {
            case .touch: attack = stretched ? 0.055 : 0.085
            case .sample: attack = 0.065
            case .contact: attack = 0.045
            }
        }

        mutating func advance(_ dt: CGFloat, joined: Bool) {
            if waiting && !joined { return }
            waiting = false
            age += dt
        }

        var phase: CGFloat { max(0, age - attack) }
        var amplitude: CGFloat {
            guard !waiting else { return 0 }
            let t = min(1, age / attack)
            return direction * strength * t * t * (3 - 2 * t) * exp(-4.2 * phase)
        }
    }
    private(set) var bend = LinkSpring(0, 120, 20)
    private(set) var lift = LinkSpring(1, 130, 13)
    private(set) var sag = LinkSpring(0, 120, 16)
    private(set) var nodes = LinkSpring(0, 160, 24)
    // Keep the free segment continuous as a short unplugged stub becomes
    // a full cable. The anchor and the cable length move independently.
    private(set) var reach = LinkSpring(150, 145, 20)
    private(set) var middle = LinkSpring(0, 160, 24)
    private var linkFocus = LinkSpring(0, 530, 46)
    private var campusFocus = LinkSpring(0, 530, 46)
    private var internetFocus = LinkSpring(0, 530, 46)

    func radius(for station: PanelStation) -> CGFloat {
        switch station {
        case .link: 3 + 1.2 * linkFocus.value
        case .campus: 3 + 1.2 * campusFocus.value
        case .internet: 4.2 + internetFocus.value
        }
    }
    private(set) var past = LinkSpring(0, 150, 24)
    private(set) var hover = LinkSpring(0, 420, 15)
    private(set) var pulses: [Pulse] = []
    private(set) var gaps: [LinkGap] = []
    private(set) var elapsed: CGFloat = 0
    private(set) var sweep = LinkSpring(0, 240, 30)
    private(set) var input: LineInput?
    private(set) var endpoint: CGFloat = 0
    private(set) var halo: CGFloat = 0
    private var pendingHalo = false
    private var endpointStart: CGFloat = 0
    private var endpointTarget: CGFloat = 0
    private var endpointAge: CGFloat = 0

    private var joined: Bool { lift.value >= 1 && sag.value <= 0 }
    var showsLooseTip: Bool { lift.value < 0.97 && sag.value < 0.5 }
    var busy: Bool { input?.busy == true && input?.gaps == nil && input?.reduce == false }
    var live: Bool {
        guard let input, input.visible, !input.reduce else { return false }
        return linkFocus.live || campusFocus.live || internetFocus.live
            || halo > 0 || reach.live || middle.live || busy || sweep.live || !pulses.isEmpty || lift.live || bend.live || hover.live || sag.live || nodes.live || past.live || endpoint != endpointTarget
    }

    mutating func aim(_ next: LineInput) {
        guard input != next else { return }
        let previous = input
        let changed = previous.map { $0.attachment != next.attachment } ?? false
        if changed { pulses.removeAll(keepingCapacity: true) }
        input = next
        sweep.target = busy ? 1 : 0
        if next.position != .connected {
            switch next.position {
            case .disconnected: bend.target = 4
            case .campus: bend.target = (next.width * 0.5).rounded()
            default: bend.target = 30
            }
            // Moving the bend is invisible only on a fully straight trace.
            if lift.target == 1 && joined { bend.settle() }
        }
        reach.target = next.position == .disconnected ? 66 : 150
        let focus = next.detailsVisible && next.gaps == nil ? next.activeStation : nil
        linkFocus.target = focus == .link ? 1 : 0
        campusFocus.target = focus == .campus ? 1 : 0
        internetFocus.target = focus == .internet ? 1 : 0
        let detailNodes = next.detailsVisible && next.position == .connected && next.gaps == nil
        middle.target = next.position == .network || next.position == .campus || detailNodes ? 1 : 0
        lift.target = next.lift
        sag.target = next.position == .uncertain ? 1 : 0
        nodes.target = (next.position == .connected && !detailNodes) || next.position == .disconnected ? 0 : 1
        past.target = next.gaps == nil ? 0 : 1
        if let current = next.gaps { gaps = current }
        hover.target = next.gaps == nil && next.visible && !next.reduce ? next.pull : 0
        let end: CGFloat = next.tone == .normal ? 1 : 0
        if end != endpointTarget {
            endpointStart = endpoint
            endpointAge = 0
            endpointTarget = end
        }
        guard let previous, previous.visible, next.visible, !next.reduce else { settle(); return }
        if changed || next.position != .connected || next.gaps != nil {
            halo = 0
            pendingHalo = false
        } else if previous.gaps == nil && previous.position != .connected && previous.position != .uncertain &&
                  previous.position != .disconnected && previous.tone != .inactive && next.tone == .normal {
            pendingHalo = true
        }
        // Don't deliver a pending landing after a reversal or in history.
        if next.position != .connected || next.lift < 1 || next.gaps != nil {
            pulses.removeAll { $0.waiting }
        }
        if next.gaps == nil {
            if next.release != previous.release {
                let travel = abs(next.releasedPull) > abs(hover.value) ? next.releasedPull : hover.value
                pluck(Pulse(min(12, 4 + abs(travel) * 0.45), trigger: .touch, pull: travel))
            } else if next.position == .connected && next.lift >= 1 {
                if changed || previous.position != .connected {
                    pluck(Pulse(9, trigger: .contact))
                } else if next.probing && !previous.probing && !previous.busy {
                    pluck(Pulse(6, trigger: .sample))
                } else if let stamp = next.resultTime, stamp != previous.resultTime,
                          (pulses.last?.age ?? 1) > 0.35 {
                    // A new successful sample gives a small pulse. Starting or
                    // cancelling a request must not look like a successful check.
                    pluck(Pulse(3, trigger: .sample))
                }
            }
        }
    }

    /// A newly opened panel has no previous on-screen pose. Start with the
    /// uncoloured, taut string, then reveal the actual break or timeline.
    mutating func reveal() {
        guard let current = input, current.visible, !current.reduce else { return }
        if current.position != .connected {
            lift.start(at: 1)
            sag.start(at: 0)
            nodes.start(at: 0)
            middle.start(at: 0)
        }
        if !gaps.isEmpty {
            past.start(at: 0)
        } else if current.gaps == nil && current.probing && current.position == .connected && pulses.isEmpty {
            pluck(Pulse(6, trigger: .sample))
        }
    }

    mutating func settle() {
        linkFocus.settle(); campusFocus.settle(); internetFocus.settle()
        reach.settle(); middle.settle()
        bend.settle(); lift.settle(); sag.settle(); nodes.settle(); past.settle(); hover.settle()
        endpoint = endpointTarget
        halo = 0
        pendingHalo = false
        sweep.settle()
        pulses.removeAll(keepingCapacity: true)
        if past.target == 0 { gaps.removeAll() }
    }

    /// A small deflection from the menu mark, never a connectivity event.
    mutating func receiveMark() {
        guard let input, input.visible, !input.reduce, !input.busy, input.gaps == nil,
              input.position == .connected, joined, pulses.isEmpty else { return }
        pluck(Pulse(2.8, trigger: .contact))
    }

    private mutating func pluck(_ pulse: Pulse) {
        if pulses.count == 4 { pulses.removeFirst() }
        pulses.append(pulse)
    }

    mutating func step(_ delta: TimeInterval) {
        guard live else { return }
        let dt = min(0.032, max(0.001, delta))
        elapsed += dt
        halo = max(0, halo - dt / 0.9)
        if pendingHalo && joined { pendingHalo = false; halo = 1 }
        linkFocus.step(dt); campusFocus.step(dt); internetFocus.step(dt)
        reach.step(dt); middle.step(dt); sweep.step(dt)
        bend.step(dt); lift.step(dt); sag.step(dt); nodes.step(dt); past.step(dt); hover.step(dt)
        // A landing transfers the rebound to the string. Hold the tip at
        // the socket and wait for a shortened, dashed trace to reach it too.
        if lift.target == 1 && lift.value > 1 { lift.settle() }
        if sag.target == 0 && sag.value < 0 { sag.settle() }
        for index in pulses.indices { pulses[index].advance(dt, joined: joined) }
        // Retire subpixel tails, but never age a pending impact.
        pulses.removeAll { !$0.waiting && ($0.age >= 1.5 || ($0.phase > 0 && abs($0.amplitude) < 0.04)) }
        if endpoint != endpointTarget {
            endpointAge += dt
            endpoint = endpointAge >= 0.2 ? endpointTarget :
                endpointStart + (endpointTarget - endpointStart) * Self.endpointCurve.value(endpointAge / 0.2)
        }
        if past.target == 0 && past.value <= 0.01 && !gaps.isEmpty { gaps.removeAll() }
    }
}


private struct LineSurface: NSViewRepresentable {
    let input: LineInput
    func makeNSView(context: Context) -> LinkSurfaceView { LinkSurfaceView() }
    func updateNSView(_ view: LinkSurfaceView, context: Context) { view.update(input) }
    static func dismantleNSView(_ view: LinkSurfaceView, coordinator: Void) { view.pause() }
}

/// Only this transparent strip invalidates while a spring or wave is live.
/// No model publication or layout is needed for an animation frame.
@MainActor
final class LinkSurfaceView: NSView {
    private let clock = PanelFrameClock()
    private var revealPending = true
    private weak var surface: StatusPanelSurface?
    var endpointCenter: CGPoint { CGPoint(x: max(50, bounds.width - 22), y: 20) }

    // Exactly one display clock and one view own the entire signal at a time.
    var inFlight = false {
        didSet { if oldValue != inFlight { refresh() } }
    }

    func advanceFlight(_ delta: TimeInterval) {
        if inFlight, delta > 0 { motion.step(delta) }
    }

    private(set) var motion = LinkMotion()
    override var isFlipped: Bool { true }
    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    override func viewWillMove(toWindow newWindow: NSWindow?) {
        if let window {
            NotificationCenter.default.removeObserver(self, name: NSWindow.didChangeOcclusionStateNotification, object: window)
        }
        if surface?.link === self { surface?.link = nil }
        surface = nil
        inFlight = false
        pause()
        super.viewWillMove(toWindow: newWindow)
    }
    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        var ancestor = superview
        while let view = ancestor {
            if let panel = view as? StatusPanelSurface {
                surface = panel
                panel.link = self
                break
            }
            ancestor = view.superview
        }
        if let window {
            NotificationCenter.default.addObserver(self, selector: #selector(refresh), name: NSWindow.didChangeOcclusionStateNotification, object: window)
            refresh()
        }
    }
    override func viewDidChangeEffectiveAppearance() {
        super.viewDidChangeEffectiveAppearance()
        needsDisplay = true
    }
    func update(_ input: LineInput) {
        guard input != motion.input else { return }
        if !input.visible {
            // The short return trip still displays the last trace. Let the
            // existing spring finish instead of resetting it on a reversal.
            if surface?.returning == true && !input.reduce { return }
            revealPending = true
        }
        motion.aim(input)
        refresh()
    }
    func contact() {
        guard surface?.returning != true else { return }
        motion.receiveMark()
        refresh()
    }
    func pause() {
        clock.stop()
        motion.settle()
    }
    @objc private func refresh() {
        needsDisplay = true
        guard let window, window.occlusionState.contains(.visible), motion.input?.visible == true else {
            pause()
            return
        }
        if revealPending {
            revealPending = false
            motion.reveal()
        }
        guard !inFlight, motion.live else { clock.stop(); return }
        clock.start(in: window) { [weak self] _, dt in
            guard let self else { return false }
            self.motion.step(dt)
            self.needsDisplay = true
            return self.motion.live
        }
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        ctx.clear(dirtyRect)
        if !inFlight { render(in: ctx) }
    }

    /// Use the resting renderer in both hosts. During flight only the path
    /// and circle interpolate. Nodes, timeline gaps and ticks stay in the
    /// live signal coordinate system as it unfurls.
    func render(in ctx: CGContext, flight: SignalFlight? = nil) {
        guard let input = motion.input else { return }
        let end = endpointCenter.x
        let ink = NSColor(Color.panelInk)
        let secondary = NSColor(Color.panelFaint)
        let warning = NSColor(Color.token("panelOrange"))
        let nodes = motion.nodes.value, past = motion.past.value, sag = motion.sag.value
        ctx.saveGState()
        defer { ctx.restoreGState() }
        ctx.setLineWidth(1.5)
        ctx.setLineCap(.round)
        ctx.setLineJoin(.round)
        func segment(_ x: CGFloat, _ y: CGFloat, _ x2: CGFloat, _ y2: CGFloat, _ color: NSColor, _ width: CGFloat = 1.5) {
            color.setStroke()
            ctx.setLineWidth(width)
            ctx.move(to: CGPoint(x: x, y: y))
            ctx.addLine(to: CGPoint(x: x2, y: y2))
            ctx.strokePath()
        }
        func circle(_ x: CGFloat, _ y: CGFloat, _ radius: CGFloat, _ color: NSColor, ring: Bool = false) {
            guard radius > 0 else { return }
            let rect = CGRect(x: x - radius, y: y - radius, width: radius * 2, height: radius * 2)
            if ring {
                color.setStroke()
                ctx.setLineWidth(1.5)
                ctx.strokeEllipse(in: rect)
            } else {
                color.setFill()
                ctx.fillEllipse(in: rect)
            }
        }

        let history = motion.gaps.isEmpty ? 0 : min(1, max(0, past))
        let scale = flight?.pose.scale ?? 1
        let source = flight?.pose.menuInk ?? 0
        // Wait until the cable is aligned before revealing its stations.
        let details = StatusPanelFlight.Pose.ease(flight?.pose.extent ?? 1, StatusPanelFlight.Pose.contact, 0.97)
        let width = 1.5 * scale * (1 - source) + (flight?.mark.pen ?? 0) * source
        let color = flight.flatMap { ink.blended(withFraction: source, of: $0.ink) } ?? ink

        func panelSpace() {
            if let flight {
                ctx.translateBy(x: flight.origin.x, y: flight.origin.y)
                ctx.scaleBy(x: scale, y: scale)
            }
        }

        // A settled timeline folds into the icon along the horizontal
        // baseline. Do not superimpose a live cable from a different state.
        let timeline = flight != nil && history == 1
        let extent = timeline ? (details > 0 ? 1.0 : 0.0) : history * details
        if extent < 1 {
            let trace = motion.path(end: end, timeline: timeline)
            let path = flight?.unfold(trace) ?? trace
            ctx.setAlpha(1 - extent)
            color.setStroke()
            ctx.setLineWidth(width)
            ctx.addPath(path)
            ctx.strokePath()
            if !timeline && motion.showsLooseTip {
                let tint = input.tone == .danger ? NSColor(Color.token("panelRed")) : input.tone == .inactive ? ink : warning
                let tip = path.currentPoint
                circle(tip.x, tip.y, 2.8 * scale * (1 - source), tint)
            }
        }
        ctx.saveGState()
        panelSpace()
        if extent > 0 {
            ctx.setAlpha(extent)
            var start: CGFloat = 0
            let range = end - 18
            for gap in motion.gaps {
                let x = 6 + (gap.first + gap.last) * range / 2
                let half = max(3.5, (gap.last - gap.first) * range / 2 + 3) * past * details
                if start < x - half { segment(start, 20, x - half, 20, ink) }
                let height: CGFloat = (gap.id == input.selected ? 6 : 3.5) * details
                let alpha: CGFloat = input.selected == nil || input.selected == gap.id ? 1 : 0.55
                segment(x, 20 - height, x, 20 + height, warning.withAlphaComponent(alpha * details), 1.6)
                start = max(start, x + half)
            }
            if start < end - 5 { segment(start, 20, end - 5, 20, ink) }
        }
        if history < 1 && details > 0 {
            if sag > 0.02 {
                ctx.saveGState()
                ctx.setAlpha(min(sag, 1) * (1 - history) * details)
                secondary.setStroke()
                ctx.setLineWidth(1.8)
                ctx.setLineDash(phase: 0, lengths: [0, 6])
                ctx.move(to: CGPoint(x: 30, y: 20))
                ctx.addQuadCurve(to: CGPoint(x: end - 6, y: 20), control: CGPoint(x: (30 + end) / 2, y: 20 + 30 * sag))
                ctx.strokePath()
                ctx.restoreGState()
            }
            ctx.setAlpha((1 - history) * details)
            circle(30, 20, motion.radius(for: .link) * nodes, ink)
            if motion.middle.value > 0 {
                circle((bounds.width / 2).rounded(), 20, motion.radius(for: .campus) * motion.middle.value, input.position == .network ? secondary : ink, ring: input.position == .network)
            }
        }
        if let marker = input.marker, input.gaps != nil {
            ctx.setAlpha(details)
            let x = 6 + marker * (end - 18)
            segment(x, 7, x, 33, secondary, 1)
        }
        ctx.restoreGState()
        ctx.setAlpha(1)
        drawEndpoint(in: ctx, at: flight?.socket(endpointCenter) ?? endpointCenter, scale: scale,
                     mark: flight?.mark, ink: flight?.ink ?? .labelColor, source: source)
    }

    /// The in-flight dot and the resting endpoint use the same live state.
    func drawEndpoint(in ctx: CGContext, at point: CGPoint, scale: CGFloat = 1,
                      mark: StatusMark? = nil, ink: NSColor = .labelColor, source: CGFloat = 0) {
        let radius = (mark?.radius ?? 0) * source + motion.radius(for: .internet) * scale * (1 - source)
        let ring = CGRect(x: point.x - radius, y: point.y - radius, width: radius * 2, height: radius * 2)
        let fill = (mark?.joined == true ? source : 0) + motion.endpoint * (1 - source)
        let stroke = (mark?.joined == true ? 0 : 1.4 * source) + 1.5 * scale * (1 - source)
        ctx.saveGState()
        func blend(_ a: NSColor, _ b: NSColor, _ amount: CGFloat) -> NSColor {
            if amount == 0 { return a }
            if amount == 1 { return b }
            return a.blended(withFraction: amount, of: b) ?? b
        }
        let green = NSColor(Color.token("panelGreen"))
        if motion.halo > 0 && source == 0 {
            let spread = 16 * scale * (1 - motion.halo)
            green.withAlphaComponent(0.42 * motion.halo * motion.halo).setFill()
            ctx.fillEllipse(in: ring.insetBy(dx: -spread, dy: -spread))
        }
        if fill > 0 {
            blend(motion.endpoint > 0 ? green : ink, ink, source).withAlphaComponent(fill).setFill()
            ctx.fillEllipse(in: ring)
        }
        if stroke > 0 {
            let end = blend(NSColor(Color.panelFaint), green, motion.endpoint)
            blend(end, ink, source).setStroke()
            ctx.setLineWidth(stroke)
            ctx.strokeEllipse(in: ring)
        }
        ctx.restoreGState()
    }
}

extension LinkMotion {
    /// Compute the standing wave coefficients just once per frame. The
    /// displacement envelope ends at the actual loose tip, not at the dot.
    func path(end: CGFloat, timeline: Bool = false) -> CGPath {
        let path = CGMutablePath()
        if timeline {
            path.move(to: CGPoint(x: 0, y: 20))
            path.addLine(to: CGPoint(x: end - 5, y: 20))
            return path
        }
        let a = min(max(0, bend.value), end - 8)
        let span = end - a
        let length = min(span, reach.value)
        // A falling tip can bounce below its resting height. Extrapolating
        // horizontally would pull a short cable off the left edge on wide panels.
        let u = min(1, lift.value)
        let horizontal = max(0, u)
        func mix(_ p: CGFloat, _ q: CGFloat) -> CGFloat { p + (q - p) * horizontal }
        let c1 = CGPoint(x: a + mix(length * 0.32, span / 3), y: 20 + 0.5 * (1 - u))
        let c2 = CGPoint(x: a + mix(length * 0.47, span * 2 / 3), y: 20 + 5 * (1 - u))
        let c3 = CGPoint(x: mix(a + length * 0.5, end - 5), y: 20 + min(27, length * 0.3) * (1 - u))
        if pulses.allSatisfy(\.waiting) && hover.value == 0 && sweep.value == 0 && sag.value == 0 {
            path.move(to: CGPoint(x: 0, y: 20))
            path.addLine(to: CGPoint(x: a, y: 20))
            path.addCurve(to: c3, control1: c1, control2: c2)
            return path
        }
        func cubic(_ t: CGFloat) -> CGPoint {
            let m = 1 - t
            let w0 = m * m * m, w1 = 3 * m * m * t, w2 = 3 * m * t * t, w3 = t * t * t
            return CGPoint(x: a * w0 + c1.x * w1 + c2.x * w2 + c3.x * w3,
                           y: 20 * w0 + c1.y * w1 + c2.y * w2 + c3.y * w3)
        }
        let cut = 1 - min(1, max(0, sag.value))
        let total = max(1, cut > 0.02 ? cubic(cut).x : a)
        let cursor = input?.cursor ?? 0
        let amplitude = 1.5 * sweep.value
        var first: CGFloat = 0, second: CGFloat = 0, third: CGFloat = 0
        for pulse in pulses {
            let t = pulse.phase
            let amplitude = pulse.amplitude
            first += amplitude * cos(38 * t)
            second += 0.45 * amplitude * cos(71 * t)
            third += 0.2 * amplitude * cos(150 * t) * exp(-5 * t)
        }
        // Limit repeated flicks without clipping the single-pulse waveform.
        let gain = min(1, 16 / max(1, abs(first) + abs(second) + abs(third)))
        func add(_ x: CGFloat, _ y: CGFloat) {
            let s = min(1, max(0, x / total))
            let phase = CGFloat.pi * s
            let envelope = sin(phase)
            var d: CGFloat = 0
            if !pulses.isEmpty {
                // The phase-shifted harmonic also needs a fixed end at the socket.
                let taper = min(1, min(s, 1 - s) * 16)
                d = gain * (first * envelope + second * sin(2 * phase + 0.6) * taper + third * sin(5 * phase))
            }
            if amplitude > 0 { d += amplitude * sin(2 * CGFloat.pi * (2.4 * s - 1.55 * elapsed)) * envelope }
            if hover.value != 0 {
                let distance = (x - cursor) / 46
                d += hover.value * exp(-distance * distance) * envelope * horizontal
            }
            let tip = CGPoint(x: x, y: y + d)
            if x == 0 { path.move(to: tip) } else { path.addLine(to: tip) }
        }
        let steps = max(2, Int((a / 5).rounded()))
        for i in 0...steps { add(a * CGFloat(i) / CGFloat(steps), 20) }
        if cut > 0.02 {
            let samples = max(40, Int(ceil(span / 5)))
            for i in 1...samples {
                let p = cubic(CGFloat(i) / CGFloat(samples) * cut)
                add(p.x, p.y)
            }
        }
        return path
    }
}
#endif
