#if os(macOS)
import SwiftUI
import AppKit
import QuartzCore

/// Distance is measured from the actual menu item, including when the window
/// is clamped against a screen edge. Reversals start at the last drawn pose.
struct StatusPanelFlight {
    struct Pose: Equatable {
        var extent, opacity, content: CGFloat
        static let closed = Self(extent: 0, opacity: 0, content: 0)
        static let open = Self(extent: 1, opacity: 1, content: 1)
        var scale: CGFloat { 0.035 + 0.965 * extent }

        // The circle and the growing strand arrive at the panel together.
        // Keep drawing both in their final geometry before switching owners.
        var travel: CGFloat {
            let remaining = max(0, 1 - extent / Self.contact)
            return 1 - remaining * remaining
        }
        static let contact: CGFloat = 0.78
        // Start with a rounded bud and let the upper edge travel down with
        // the widening surface. At contact the window is already at rest.
        var lift: CGFloat { 1 - Self.ease(extent, 0, Self.contact) }
        var bend: CGFloat {
            let span = 4 * travel * (1 - travel)
            return span * Self.ease(extent, 0.055, 0.49)
        }
        var menuInk: CGFloat { 1 - Self.ease(extent, 0.18, Self.contact) }
        var carrying: Bool { extent < 0.999 }
        var acceptsPointer: Bool { extent >= 0.9 }

        static func ease(_ value: CGFloat, _ lower: CGFloat, _ upper: CGFloat) -> CGFloat {
            let t = min(1, max(0, (value - lower) / (upper - lower)))
            return t * t * (3 - 2 * t)
        }

        // Don't let text compete with the stroke as it crosses the header.
        var textOpacity: CGFloat { content * Self.ease(travel, 0.7, 0.91) }

        func center(from start: CGPoint, landing: CGPoint) -> CGPoint {
            if travel == 0 { return start }
            if travel == 1 { return landing }
            // Lead vertically as the mark leaves the menu, then ease right
            // (or left, at a screen edge) into the end of the line.
            let width = landing.x - start.x
            let height = landing.y - start.y
            return CGPoint(x: start.x + width * travel * (0.52 + 0.48 * travel),
                           y: start.y + height * travel * (1.38 - 0.38 * travel))
        }

        func transform(size: CGSize, pivot: CGPoint, fromLeft: CGFloat, flipped: Bool) -> CGAffineTransform {
            let top = flipped ? 0.0 : size.height
            return CGAffineTransform(a: scale, b: 0, c: 0, d: scale,
                                     tx: (fromLeft - pivot.x) * (1 - scale),
                                     ty: (top - pivot.y) * (1 - scale))
        }
    }

    let opening: Bool
    let origin: Pose
    let duration: Double
    /// 反向时沿用上一帧的速度。
    let velocity: CGFloat
    private static let glide = 0.12

    init(opening: Bool, from origin: Pose, velocity: CGFloat = 0) {
        self.origin = origin
        self.opening = opening
        self.velocity = velocity
        let distance = opening ? 1 - origin.extent : origin.extent
        duration = (opening ? 0.59 : 0.39) * (0.38 + 0.62 * sqrt(max(0, distance)))
    }

    func speed(at elapsed: TimeInterval) -> CGFloat {
        let step = 0.004, before = max(0, elapsed - step)
        return (sample(elapsed + step).extent - sample(before).extent) / (elapsed + step - before)
    }

    func sample(_ elapsed: TimeInterval) -> Pose {
        if elapsed <= 0 { return origin }
        let end: Pose = opening ? .open : .closed
        if elapsed >= duration { return end }
        let progress = elapsed / duration
        // A critically damped response with zero endpoint velocities.
        // Collapse the glass promptly, leaving time for the mark to settle.
        let speed = opening ? 8.1 : 6.8
        let lead = opening ? 0.70 : 0.55
        let t = progress * (lead + progress * (3 - 2 * lead + (lead - 2) * progress))
        let size = min(1, max(0, (1 - (1 + speed * t) * exp(-speed * t))
                                    / (1 - (1 + speed) * exp(-speed))))
        func mix(_ a: CGFloat, _ b: CGFloat, _ fraction: Double) -> CGFloat {
            a + (b - a) * fraction
        }
        let left = max(0, 1 - elapsed / Self.glide)
        let carried = velocity * elapsed * left * left
        return Pose(extent: min(1, max(0, mix(origin.extent, end.extent, size) + carried)),
                    opacity: mix(origin.opacity, end.opacity, opening ? Pose.ease(size, 0, 0.42) : Pose.ease(size, 0.45, 0.96)),
                    content: mix(origin.content, end.content, opening ? Pose.ease(size, 0.28, 0.84) : Pose.ease(size, 0.12, 0.65)))
    }
}

/// The backing view always has its final text width. Animate its container,
/// never a screen capture or a bitmap of the account form.
@MainActor
final class StatusPanelSurface: NSView {
    private let bodyView: NSView
    private let plane = NSView()
    private let material: NSView
    weak var link: LinkSurfaceView?
    var returning = false
    private(set) var headroom: CGFloat = 0

    // Reserve the short path above the panel once. Keep the document at its
    // measured size, and animate only the glass layer inside the fixed window.
    func setHeadroom(_ amount: CGFloat) {
        guard let panel = window as? ConnectionPanel, amount != headroom else { return }
        let delta = amount - headroom
        headroom = amount
        panel.inTransit = amount > 0
        let resizing = plane.autoresizingMask
        plane.autoresizingMask = []
        var frame = panel.frame
        frame.size.height += delta
        panel.setFrame(frame, display: false)
        plane.autoresizingMask = resizing
    }

    private func transform(_ pose: StatusPanelFlight.Pose, pivot: CGPoint, left: CGFloat) -> CGAffineTransform {
        var result = pose.transform(size: plane.bounds.size, pivot: pivot, fromLeft: left, flipped: plane.isFlipped)
        result.ty += headroom * pose.lift * (plane.isFlipped ? -1 : 1)
        return result
    }

    init(frame: NSRect, content: NSView) {
        bodyView = content
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) {
            let glass = NSGlassEffectView(frame: frame)
            glass.style = .regular
            glass.cornerRadius = 19
            glass.contentView = content
            material = glass
        } else {
            material = Self.popover(frame, content)
        }
        #else
        material = Self.popover(frame, content)
        #endif
        super.init(frame: frame)
        wantsLayer = true
        plane.frame = bounds
        plane.autoresizingMask = [.width, .height]
        plane.wantsLayer = true
        plane.layer?.cornerCurve = .continuous
        plane.layer?.cornerRadius = 19
        plane.layer?.masksToBounds = true
        material.autoresizingMask = [.width, .height]
        addSubview(plane)
        plane.addSubview(material)
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError() }

    private static func popover(_ frame: NSRect, _ content: NSView) -> NSView {
        let effect = NSVisualEffectView(frame: frame)
        effect.state = .active
        effect.blendingMode = .behindWindow
        effect.material = .popover
        effect.wantsLayer = true
        effect.layer?.cornerCurve = .continuous
        effect.layer?.cornerRadius = 16
        effect.layer?.masksToBounds = true
        effect.layer?.borderWidth = 0.5
        effect.layer?.borderColor = NSColor(white: 0.55, alpha: 0.4).cgColor
        effect.addSubview(content)
        return effect
    }

    /// Origin of the actual signal strip, in screen coordinates. Its width,
    /// vertical position and monitor can change while the panel is opening.
    func signalOrigin(for pose: StatusPanelFlight.Pose, fromLeft: CGFloat) -> CGPoint? {
        guard let window, let link, link.window === window, link.bounds.width > 50,
              link.isDescendant(of: plane) else { return nil }
        let origin = link.convert(CGPoint.zero, to: plane)
        guard origin.y >= 0, origin.y < plane.bounds.height else { return nil }
        let scaled = origin.applying(transform(pose, pivot: .zero, left: fromLeft))
        return window.convertPoint(toScreen: convert(scaled, to: nil))
    }

    func apply(_ pose: StatusPanelFlight.Pose, fromLeft: CGFloat) {
        guard let layer = plane.layer else { return }
        let size = plane.bounds.size
        let pivot = CGPoint(x: size.width * layer.anchorPoint.x, y: size.height * layer.anchorPoint.y)
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        layer.cornerRadius = min(size.height * 0.5, 19 / max(0.26, pose.scale))
        layer.setAffineTransform(transform(pose, pivot: pivot, left: fromLeft))
        bodyView.alphaValue = pose.textOpacity
        CATransaction.commit()
    }
}

/// The menu item and the moving view share a single vector drawing.
struct StatusMark {
    let symbol: LinkPresentation.Symbol
    let shape: PanelWave.Shape
    var joined: Bool { symbol == .connected || symbol == .active }
    var level: Bool { joined || symbol == .unknown }
    var radius: CGFloat { joined ? 2.7 : 2.2 }
    var center: CGPoint { CGPoint(x: 17.6, y: level ? 8 : 6.3) }
    static let size = CGSize(width: 22, height: 16)

    var image: NSImage {
        let image = NSImage(size: Self.size, flipped: true) { _ in
            NSColor.black.set()
            stroke()
            let dot = NSBezierPath(ovalIn: NSRect(x: center.x - radius, y: center.y - radius,
                                                 width: 2 * radius, height: 2 * radius))
            dot.lineWidth = 1.4
            if joined { dot.fill() } else { dot.stroke() }
            return true
        }
        image.isTemplate = true
        return image
    }

    func center(on button: CGPoint) -> CGPoint {
        CGPoint(x: button.x + center.x - Self.size.width / 2,
                y: button.y - center.y + Self.size.height / 2)
    }

    // The menu template and the first/last animation frames use the same path.
    var strand: CGPath {
        let path = CGMutablePath()
        path.move(to: CGPoint(x: 1.5, y: center.y))
        switch symbol {
        case .connected:
            path.addLine(to: CGPoint(x: 14, y: 8))
        case .unknown:
            path.addLine(to: CGPoint(x: 9.4, y: 8))
        case .active:
            let a = shape.amplitude
            path.addCurve(to: CGPoint(x: 5.6, y: 8 - a), control1: CGPoint(x: 3.5, y: 8), control2: CGPoint(x: 3.5, y: 8 - a))
            path.addCurve(to: CGPoint(x: 9.8, y: 8 + a), control1: CGPoint(x: 7.7, y: 8 - a), control2: CGPoint(x: 7.7, y: 8 + a))
            path.addCurve(to: CGPoint(x: 14, y: 8), control1: CGPoint(x: 11.9, y: 8 + a), control2: CGPoint(x: 11.9, y: 8))
        case .disconnected:
            path.addCurve(to: CGPoint(x: 5, y: 10.9), control1: CGPoint(x: 3.7, y: center.y), control2: CGPoint(x: 4.8, y: 7.5))
        case .cut:
            path.addLine(to: CGPoint(x: 6, y: center.y))
            path.addCurve(to: CGPoint(x: 11.3, y: 12.1), control1: CGPoint(x: 9.3, y: center.y), control2: CGPoint(x: 11, y: 7.8))
        }
        return path
    }

    var pen: CGFloat { symbol == .active ? 1.6 * shape.thickness : 1.6 }

    func stroke() {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        ctx.saveGState()
        ctx.setLineCap(.round)
        ctx.setLineWidth(pen)
        ctx.addPath(strand)
        ctx.strokePath()
        ctx.restoreGState()
    }
}

/// A single open strand, sampled by distance. An active wave can have many
/// more vertices than the quiet line, and a broken trace can be very short.
struct StrandSamples {
    private var samples: [(point: CGPoint, distance: CGFloat)] = []
    private var length: CGFloat = 0

    init(_ path: CGPath) {
        path.flattened(threshold: 0.08).applyWithBlock { element in
            guard element.pointee.type == .moveToPoint || element.pointee.type == .addLineToPoint else { return }
            let p = element.pointee.points[0]
            if let previous = samples.last?.point {
                let distance = hypot(p.x - previous.x, p.y - previous.y)
                if distance == 0 { return }
                length += distance
            }
            samples.append((p, length))
        }
    }

    func point(_ fraction: CGFloat) -> CGPoint {
        guard let a = samples.first, let b = samples.last else { return .zero }
        if fraction <= 0 { return a.point }
        if fraction >= 1 || length == 0 { return b.point }
        let distance = fraction * length
        var lo = 0, hi = samples.count - 1
        while hi - lo > 1 {
            let mid = (lo + hi) / 2
            if samples[mid].distance < distance { lo = mid } else { hi = mid }
        }
        let p = samples[lo], q = samples[hi]
        let mix = (distance - p.distance) / (q.distance - p.distance)
        return CGPoint(x: p.point.x + mix * (q.point.x - p.point.x),
                       y: p.point.y + mix * (q.point.y - p.point.y))
    }

    var fractions: [CGFloat] {
        length > 0 ? samples.map { $0.distance / length } : []
    }
}

/// Coordinates here are local to the flying view, positive y down. The cable
/// leaves the icon by its root. Its free tip follows the actual live cable,
/// independently of the socket (which may be far away on a broken network).
struct SignalFlight {
    let pose: StatusPanelFlight.Pose
    let mark: StatusMark
    let source: StrandSamples
    var icon: CGPoint
    var origin: CGPoint
    var ink: NSColor

    func socket(_ destination: CGPoint) -> CGPoint {
        pose.center(from: CGPoint(x: icon.x + mark.center.x, y: icon.y + mark.center.y),
                    landing: CGPoint(x: origin.x + destination.x * pose.scale,
                                     y: origin.y + destination.y * pose.scale))
    }

    // Both groups must fit before switching hosts. The strand starts at
    // the left clip edge once it is fully extended.
    func fits(in bounds: CGRect, end: CGPoint) -> Bool {
        let center = socket(end)
        let start = pose.center(from: CGPoint(x: icon.x + 1.5, y: icon.y + mark.center.y),
                                landing: CGPoint(x: origin.x, y: origin.y + 20 * pose.scale))
        return min(start.y, center.y) >= bounds.minY + 12 &&
            start.x >= bounds.minX && center.x + 6 <= bounds.maxX &&
            max(start.y, center.y) + 8 <= bounds.maxY
    }

    func unfold(_ target: CGPath) -> CGPath {
        let progress = pose.travel
        if progress == 0 {
            var m = CGAffineTransform(translationX: icon.x, y: icon.y)
            let path = mark.strand
            return path.copy(using: &m) ?? path
        }
        if progress >= 1 {
            var m = CGAffineTransform(a: pose.scale, b: 0, c: 0, d: pose.scale, tx: origin.x, ty: origin.y)
            return target.copy(using: &m) ?? target
        }
        let path = CGMutablePath()
        let destination = StrandSamples(target)
        // Include every original vertex. At contact the flight tends to the
        // rendered trace, even for a moving wave or a truncated dotted path.
        let knots = (destination.fractions + source.fractions + (0...32).map { CGFloat($0) / 32 }).sorted()
        let arc = pose.bend
        var previous: CGFloat = -1
        for u in knots where u > previous {
            let p = source.point(u)
            let q = destination.point(u)
            let start = CGPoint(x: icon.x + p.x, y: icon.y + p.y)
            let end = CGPoint(x: origin.x + pose.scale * q.x, y: origin.y + pose.scale * q.y)
            // A shallow travelling bend keeps the root ahead of the tip.
            // Both offsets vanish with zero speed at the contact surface.
            var point = pose.center(from: start, landing: end)
            point.y += arc * (4.5 * (1 - u) - 4 * sin(.pi * u))
            if previous < 0 { path.move(to: point) } else { path.addLine(to: point) }
            previous = u
        }
        return path
    }
}

/// Carries the entire trace, including its socket, as one non-interactive layer.
/// Changing hosts cannot leave a second, stationary strand behind.
@MainActor
private final class FlyingMarkView: NSView {
    let mark: StatusMark
    private let source: StrandSamples
    private let ink: NSColor
    private weak var link: LinkSurfaceView?
    private weak var helper: NSView?
    private var drawing: SignalFlight?
    private var contacted = false
    override var isFlipped: Bool { true }

    init(mark: StatusMark, button: NSStatusBarButton, helper: NSView) {
        self.helper = helper
        self.mark = mark
        source = StrandSamples(mark.strand)
        var color = NSColor.black
        button.effectiveAppearance.performAsCurrentDrawingAppearance {
            color = NSColor.labelColor.usingColorSpace(.sRGB) ?? .black
        }
        ink = color
        super.init(frame: .zero)
        setAccessibilityElement(false)
        wantsLayer = true
        layerContentsRedrawPolicy = .onSetNeedsDisplay
    }

    @available(*, unavailable)
    required init?(coder: NSCoder) { fatalError() }

    override func hitTest(_ point: NSPoint) -> NSView? { nil }

    static func bounds(for panel: CGRect, button: CGPoint) -> CGRect {
        panel.union(CGRect(origin: button, size: .zero)).insetBy(dx: -18, dy: -14).integral
    }

    func update(_ pose: StatusPanelFlight.Pose, button: NSPoint, surface: StatusPanelSurface, left: CGFloat, delta: TimeInterval) {
        guard let helper, let window = helper.window else { return }
        guard pose.carrying, let line = surface.link, line.motion.input != nil,
              let target = surface.signalOrigin(for: pose, fromLeft: left), let panel = surface.window else {
            releaseSignal()
            return
        }
        if line !== link {
            releaseSignal()
            link = line
            line.inFlight = true
        }
        line.advanceFlight(delta)
        if pose.travel == 1 && !contacted && !surface.returning {
            contacted = true
            line.contact()
        }

        let area = Self.bounds(for: panel.frame, button: button)
        if !window.frame.contains(area) { window.setFrame(window.frame.union(area), display: false) }
        // Work in the panel's top-left coordinate space until a host is chosen.
        let menu = CGPoint(x: button.x - panel.frame.minX - StatusMark.size.width / 2,
                           y: panel.frame.maxY - button.y - StatusMark.size.height / 2)
        let origin = CGPoint(x: target.x - panel.frame.minX, y: panel.frame.maxY - target.y)
        var frameState = SignalFlight(pose: pose, mark: mark, source: source, icon: menu, origin: origin, ink: ink)
        let host = frameState.fits(in: surface.bounds, end: line.endpointCenter) && pose.lift == 0 ? surface : helper
        // The two surfaces may have opposite appearances. Switch contrast
        // at the glass boundary while keeping the circle's fill independent.
        let depth = frameState.socket(line.endpointCenter).y - surface.headroom * (1 - pose.lift)
        line.effectiveAppearance.performAsCurrentDrawingAppearance {
            let inside = NSColor(Color.panelInk).usingColorSpace(.sRGB) ?? ink
            frameState.ink = ink.blended(withFraction: StatusPanelFlight.Pose.ease(depth, 4, 13), of: inside) ?? ink
        }
        let transferred = superview !== host
        if transferred {
            removeFromSuperview()
            host.addSubview(self)
        }
        frame = host.bounds
        if host === helper {
            let dx = panel.frame.minX - window.frame.minX, dy = window.frame.maxY - panel.frame.maxY
            frameState.icon.x += dx
            frameState.icon.y += dy
            frameState.origin.x += dx
            frameState.origin.y += dy
        }
        drawing = frameState
        needsDisplay = true
        // AppKit can defer the first draw after reparenting by a full refresh.
        if transferred { displayIfNeeded() }
    }

    func releaseSignal() {
        link?.inFlight = false
        link = nil
        drawing = nil
        removeFromSuperview()
    }

    override func draw(_ dirtyRect: NSRect) {
        guard let ctx = NSGraphicsContext.current?.cgContext else { return }
        ctx.clear(dirtyRect)
        guard let link, let drawing else { return }
        link.effectiveAppearance.performAsCurrentDrawingAppearance {
            link.render(in: ctx, flight: drawing)
        }
    }
}

/// The moving mark can cross the menu bar. Its non-interactive helper never
/// takes focus, participates in the Dock, or hosts application content.
@MainActor
final class StatusPanelMotion {
    private weak var panel: NSWindow?
    private weak var button: NSStatusBarButton?
    private var mark: NSPanel?
    private var markView: FlyingMarkView?
    private var finishing = false
    private let clock = PanelFrameClock()
    private var pose: StatusPanelFlight.Pose = .closed
    private var path: StatusPanelFlight?
    private var start: CFTimeInterval?
    private var elapsed: TimeInterval = 0
    private var usingTemplate = false
    private var point: NSPoint
    private var completion: (() -> Void)?
    var closing: Bool { path?.opening == false }
    var acceptsPointer: Bool { path == nil || (!closing && pose.acceptsPointer) }

    private static let arrows: [NSImage] = (0...12).map { step in
        let image = NSImage(size: NSSize(width: 22, height: 16), flipped: true) { _ in
            let path = NSBezierPath()
            path.lineWidth = 1.6
            path.lineCapStyle = .round
            path.lineJoinStyle = .round
            path.move(to: NSPoint(x: 7, y: 10))
            path.line(to: NSPoint(x: 11, y: 6))
            path.line(to: NSPoint(x: 15, y: 10))
            NSColor.black.withAlphaComponent(CGFloat(step) / 12).setStroke()
            path.stroke()
            return true
        }
        image.isTemplate = true
        return image
    }

    init(panel: NSWindow, button: NSStatusBarButton, point: NSPoint) {
        self.panel = panel
        self.button = button
        self.point = point
    }

    func move(opening: Bool, point: NSPoint, mark symbol: StatusMark, finished: @escaping () -> Void) {
        guard let panel, !finishing else { return }
        self.point = point
        completion = finished
        (panel.contentView as? StatusPanelSurface)?.returning = !opening
        if pose == (opening ? .open : .closed) {
            finish(open: opening)
            return
        }
        path = StatusPanelFlight(opening: opening, from: pose, velocity: path?.speed(at: elapsed) ?? 0)
        elapsed = 0
        start = nil
        guard !PanelWindowMotion.reduced, let button, button.window?.screen == panel.screen else {
            finish(open: opening)
            return
        }
        if mark == nil {
            let bounds = FlyingMarkView.bounds(for: panel.frame, button: point)
            let win = NSPanel(contentRect: bounds,
                              styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: false)
            win.isReleasedWhenClosed = false
            win.isOpaque = false
            win.backgroundColor = .clear
            win.ignoresMouseEvents = true
            win.level = NSWindow.Level(rawValue: NSWindow.Level.statusBar.rawValue + 1)
            win.hasShadow = false
            win.animationBehavior = .none
            win.collectionBehavior = [.transient, .moveToActiveSpace, .fullScreenAuxiliary, .ignoresCycle]
            win.hidesOnDeactivate = false
            win.isExcludedFromWindowsMenu = true
            win.setAccessibilityElement(false)
            let helper = NSView(frame: NSRect(origin: .zero, size: bounds.size))
            win.contentView = helper
            markView = FlyingMarkView(mark: symbol, button: button, helper: helper)
            win.setFrame(bounds, display: false)
            mark = win
        }
        draw(pose, in: panel)
        if mark?.isVisible == false {
            mark?.displayIfNeeded()
            mark?.orderFrontRegardless()
        }
        clock.start(in: panel) { [weak self, weak panel] t, dt in
            guard let self, let panel, let path = self.path else { return false }
            let start = self.start ?? (t - dt)
            self.start = start
            guard t - start < path.duration, panel.isVisible, !PanelWindowMotion.reduced else {
                self.finish(open: path.opening)
                return false
            }
            self.elapsed = t - start
            self.draw(path.sample(t - start), in: panel, delta: dt)
            return true
        }
    }

    private func draw(_ pose: StatusPanelFlight.Pose, in panel: NSWindow, delta: TimeInterval = 0) {
        self.pose = pose
        let left = min(panel.frame.width - 6, max(6, point.x - panel.frame.minX))
        let surface = panel.contentView as? StatusPanelSurface
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }
        if let surface, surface.headroom == 0 && (pose.lift > 0 || closing) {
            surface.setHeadroom(max(0, min(28, point.y - panel.frame.maxY)))
        }
        // Glass draws its rim outside the content layer. Fade the entire
        // window so the rim disappears with the fill, leaving the mark alone.
        if panel.alphaValue != pose.opacity { panel.alphaValue = pose.opacity }
        surface?.apply(pose, fromLeft: left)
        // Give the exact resting glyph back to the menu before removing
        // the helper. Never fade an almost-horizontal stroke into an empty frame.
        if let button, let markView {
            if pose.extent < 0.005 {
                if !usingTemplate {
                    button.image = markView.mark.image
                    usingTemplate = true
                }
            } else {
                usingTemplate = false
                let fraction = StatusPanelFlight.Pose.ease(pose.extent, 0.20, 0.48)
                let arrow = Self.arrows[Int((fraction * CGFloat(Self.arrows.count - 1)).rounded())]
                if button.image !== arrow { button.image = arrow }
            }
        }
        if let view = markView, let surface {
            view.isHidden = usingTemplate
            view.update(pose, button: point, surface: surface, left: left, delta: delta)
        }
    }

    func settle() {
        guard let path else { return }
        finish(open: path.opening)
    }

    func cancel() {
        (panel?.contentView as? StatusPanelSurface)?.returning = false
        completion = nil
        (panel?.contentView as? StatusPanelSurface)?.setHeadroom(0)
        clock.stop()
        path = nil
        hideMark()
    }

    private func hideMark() {
        markView?.releaseSignal()
        markView = nil
        usingTemplate = false
        mark?.orderOut(nil)
        mark = nil
    }

    private func finish(open: Bool) {
        guard !finishing else { return }
        finishing = true
        clock.stop()
        path = nil
        hideMark()
        pose = open ? .open : .closed
        if let panel {
            if !open { panel.alphaValue = 0 }
            else { (panel.contentView as? StatusPanelSurface)?.setHeadroom(0) }
            draw(pose, in: panel)
            if open {
                // Reduced motion can open without a flying mark.
                button?.image = Self.arrows.last
                panel.alphaValue = 1
            }
        }
        let done = completion
        completion = nil
        finishing = false
        done?()
    }
}
#endif
