#if os(macOS)
import AppKit
import QuartzCore

/// One-shot unless another frame is requested. Bind to the target display and
/// use the common modes so a mouse drag doesn't suspend the current motion.
@MainActor
final class PanelFrameClock {
    private final class Target: NSObject {
        weak var clock: PanelFrameClock?
        @MainActor @objc func tick(_ link: CADisplayLink) {
            guard let clock else { link.invalidate(); return }
            guard clock.link === link else { return }
            let t = link.targetTimestamp
            let dt = min(0.032, max(0.001, t - (clock.last ?? link.timestamp)))
            clock.last = t
            if clock.step?(t, dt) != true, clock.link === link { clock.stop() }
        }
    }
    private var last: TimeInterval?
    private var step: ((TimeInterval, TimeInterval) -> Bool)?
    private var link: CADisplayLink?
    var running: Bool { link != nil }

    func start(in window: NSWindow, step: @escaping (TimeInterval, TimeInterval) -> Bool) {
        guard !running else { return }
        let target = Target()
        target.clock = self
        let link = window.displayLink(target: target, selector: #selector(Target.tick(_:)))
        self.link = link
        self.step = step
        link.add(to: .main, forMode: .common)
    }

    func stop() {
        link?.invalidate()
        link = nil
        step = nil
        last = nil
    }

    deinit { link?.invalidate() }
}

struct PanelCurve {
    let x1, y1, x2, y2: Double
    static let move = PanelCurve(x1: 0.32, y1: 0.72, x2: 0, y2: 1)
    // Window height changes expose text as they move. Keep the opening half
    // readable even when layout takes a frame, then ease into the final edge.
    static let resize = PanelCurve(x1: 0.30, y1: 0.23, x2: 0.28, y2: 1)
    static let fade = PanelCurve(x1: 0, y1: 0, x2: 0.58, y2: 1)

    /// The time axis of a cubic timing function isn't the curve parameter.
    func value(_ progress: Double) -> CGFloat {
        if progress <= 0 { return 0 }
        if progress >= 1 { return 1 }
        func cubic(_ t: Double, _ a: Double, _ b: Double) -> Double {
            let u = 1 - t
            return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t
        }
        var low = 0.0, high = 1.0
        for _ in 0..<16 {
            let mid = (low + high) * 0.5
            if cubic(mid, x1, x2) < progress { low = mid } else { high = mid }
        }
        return cubic((low + high) * 0.5, y1, y2)
    }
}

/// Animate the actual window from its current frame. Do not queue a second
/// AppKit animator proxy behind a change of tab, or animate its content twice.
@MainActor
final class PanelWindowMotion {
    private weak var window: NSWindow?
    static let panelDuration = 0.34
    static let paneDuration = 0.28
    private let resizeClock = PanelFrameClock()
    private let revealClock = PanelFrameClock()
    private struct Resize {
        let from, to: NSRect
        let duration: TimeInterval
        let curve: PanelCurve
        var start: TimeInterval?
    }
    private var resizePath: Resize?
    private var finalMinimum: NSSize?
    private(set) var measured = false

    init(_ win: NSWindow) { window = win }

    static var reduced: Bool { NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }

    func prepare() {
        guard let win = window, !Self.reduced else { return }
        win.alphaValue = 0
    }

    func reveal() {
        guard let win = window, win.alphaValue != 1 else { return }
        let duration = 0.2
        let start = CACurrentMediaTime()
        if let layer = win.contentView?.layer {
            // Scale the backing layer around its centre without resizing the
            // window or relaying out text while the first measurement arrives.
            let appear = CABasicAnimation(keyPath: "transform.scale")
            appear.fromValue = 0.96
            appear.toValue = 1
            appear.duration = duration
            appear.timingFunction = CAMediaTimingFunction(controlPoints: 0.32, 0.72, 0, 1)
            layer.add(appear, forKey: "panel.reveal")
        }
        revealClock.start(in: win) { [weak win] time, _ in
            guard let win else { return false }
            let fraction = Self.reduced ? 1 : (time - start) / duration
            win.alphaValue = PanelCurve.move.value(fraction)
            return fraction < 1
        }
    }

    private func place(_ frame: NSRect, in win: NSWindow) {
        if win.frame != frame { win.setFrame(frame, display: true) }
    }

    // Resolve the target before AppKit takes over the window or suspends
    // its display link. A restored pane must never keep an intermediate size.
    func settle() {
        guard let win = window, resizePath != nil || revealClock.running else { return }
        let frame = resizePath?.to
        let minimum = finalMinimum
        cancel()
        if let frame, win.frame != frame { win.setFrame(frame, display: true) }
        if let minimum, win.minSize != minimum { win.minSize = minimum }
    }

    func cancel(restoringOpacity: Bool = true) {
        revealClock.stop()
        resizeClock.stop()
        window?.contentView?.layer?.removeAnimation(forKey: "panel.reveal")
        if restoringOpacity { window?.alphaValue = 1 }
        resizePath = nil
        finalMinimum = nil
    }

    private func finish(_ win: NSWindow) {
        if let minimum = finalMinimum, win.minSize != minimum { win.minSize = minimum }
        resizePath = nil
        finalMinimum = nil
    }

    func resize(_ destination: NSRect, duration: Double, minimum: NSSize? = nil, curve: PanelCurve = .resize) {
        guard let win = window else { return }
        let animate = duration > 0 && measured && win.isVisible && win.occlusionState.contains(.visible)
            && !win.isMiniaturized && !Self.reduced
        measured = true
        finalMinimum = minimum
        if animate && destination == resizePath?.to { return }
        let from = win.frame
        if let minimum, win.minSize.height > minimum.height { win.minSize = minimum }
        guard from != destination, animate else {
            resizeClock.stop()
            place(destination, in: win)
            finish(win)
            return
        }
        // Reuse the same display link if a new tab or a corrected measurement
        // arrives mid-flight. A quick reversal only travels the exposed portion.
        var interval = duration
        if let path = resizePath, destination == path.from, path.to.height != destination.height {
            let fraction = abs((from.height - destination.height) / (path.to.height - destination.height))
            interval *= min(1, max(0.4, fraction))
        }
        resizePath = Resize(from: from, to: destination, duration: interval, curve: curve)
        resizeClock.start(in: win) { [weak self, weak win] time, dt in
            guard let self, let win, let path = self.resizePath else { return false }
            let from = path.from, destination = path.to
            // Start on the first drawable frame. After that, use presentation
            // time so a slow layout can't keep the window moving past its fade.
            let start = path.start ?? (time - dt)
            self.resizePath?.start = start
            let phase = (time - start) / path.duration
            guard phase < 1, !Self.reduced, win.isVisible, !win.isMiniaturized else {
                self.place(destination, in: win)
                self.finish(win)
                return false
            }
            let f = path.curve.value(phase)
            func mix(_ a: CGFloat, _ b: CGFloat) -> CGFloat { (a + (b - a) * f).rounded() }
            let height = mix(from.height, destination.height)
            let frame = NSRect(x: mix(from.minX, destination.minX),
                               y: mix(from.maxY, destination.maxY) - height,
                               width: mix(from.width, destination.width), height: height)
            self.place(frame, in: win)
            return true
        }
    }
}

struct PanelPull {
    let origin: NSPoint
    let frame: NSRect

    /// Use absolute screen coordinates for the whole gesture, including when
    /// the titlebar appears. Moving the window mustn't feed back into the delta.
    func update(_ point: NSPoint, detached: Bool) -> (frame: NSRect, detach: Bool) {
        let dx = point.x - origin.x, dy = point.y - origin.y
        let distance = hypot(dx, dy)
        let detach = detached || distance >= DashboardLayout.detachDistance
        // Ease the initial resistance out before the threshold. A hard
        // switch from 40% to 100% at 18 pt would jump by about 11 pt.
        let t = min(1, distance / DashboardLayout.detachDistance)
        let factor: CGFloat = detached ? 1 : 0.4 + 0.6 * t * t * (3 - 2 * t)
        var result = frame.offsetBy(dx: (dx * factor).rounded(), dy: (dy * factor).rounded())
        if detach { result.size.height += DashboardLayout.titlebarInset }
        return (result, detach)
    }
}

/// The status item stays a monochrome template. Only change its wave while a
/// check is in progress. A reduced-motion user sees a static wave.
enum PanelWave {
    // A full turn in 700 ms at up to 120 Hz. Reuse the same frames in reverse.
    static let halfCycle = 42
    static let riseDuration: TimeInterval = 0.12
    static func index(at elapsed: Double) -> Int {
        let phase = max(0, elapsed).truncatingRemainder(dividingBy: 0.7) / 0.7
        return Int(((1 - abs(2 * phase - 1)) * Double(halfCycle)).rounded())
    }
    struct Shape: Equatable {
        let amplitude: CGFloat
        let thickness: CGFloat

        static let resting = Shape(amplitude: 0, thickness: 1)

        // Blend from the actual last frame. A new check can interrupt a
        // settling wave before it has returned to a straight line.
        func starting(from prior: Shape, elapsed: TimeInterval) -> Shape {
            let t = PanelCurve.fade.value(elapsed / PanelWave.riseDuration)
            if t == 1 { return self }
            return Shape(amplitude: prior.amplitude + (amplitude - prior.amplitude) * t,
                         thickness: prior.thickness + (thickness - prior.thickness) * t)
        }

        func settling(_ elapsed: TimeInterval) -> Shape {
            let weight = 1 - PanelCurve.fade.value(elapsed / 0.18)
            return Shape(amplitude: amplitude * weight, thickness: 1 + (thickness - 1) * weight)
        }
    }

    static func shape(_ index: Int) -> Shape {
        let scale = 1 - 2 * CGFloat(index) / CGFloat(halfCycle)
        // Keep a hairline when the flipped path passes through zero on 1x displays.
        return Shape(amplitude: 2.6 * scale, thickness: max(0.45, abs(scale)))
    }
}
#endif
