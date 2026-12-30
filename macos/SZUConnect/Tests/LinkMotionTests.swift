import AppKit

/// Exercise the actual drawing path without a window or a running display link.
func checkLinkGeometry(_ expect: (Bool, String) -> Void) {
    for hz in [60, 120] {
        let dt = 1.0 / Double(hz)
        for width: CGFloat in [300, 680, 1280] {
            let end = width - 22
            let stop = end - 5
            let online = LineInput(position: .connected, tone: .normal, lift: 1, busy: false, width: width)
            var detail = online
            detail.detailsVisible = true
            var expanded = LinkMotion()
            expanded.aim(detail)
            expect(expanded.nodes.value == 1 && expanded.middle.value == 1, "Show all three stations in connected details")
            for (x, target) in [(30.0 as CGFloat, PanelStation.link), (width / 2, .campus), (end, .internet)] {
                let point = CGPoint(x: x, y: 20)
                expect(LineInput.station(at: point, width: width, position: .connected, detailsVisible: true) == target,
                       "Each visible station has a separate destination")
                expect(LineInput.station(at: point, width: width, position: .connected, detailsVisible: false) == nil,
                       "An unmarked line retains its check action")
                expect(LineInput.station(at: CGPoint(x: x, y: 36), width: width, position: .campus, detailsVisible: false) == target,
                       "No check action between a visible dot and its caption")
                expect(LineInput.station(at: CGPoint(x: x, y: 36), width: width, position: .connected, detailsVisible: true) == nil,
                       "Hidden captions do not enlarge the connected targets")
            }
            func radii() -> [CGFloat] { PanelStation.allCases.map { expanded.radius(for: $0) } }
            let rest = radii()
            for station in PanelStation.allCases {
                let before = radii()
                detail.activeStation = station
                expanded.aim(detail)
                expect(radii() == before && expanded.live, "Changing the selection preserves the first frame")
                expanded.step(dt)
                let goal: CGFloat = station == .internet ? 5.2 : 4.2
                let index = PanelStation.allCases.firstIndex(of: station)!
                expect((rest[index]..<goal).contains(radii()[index]) && radii()[index] > rest[index],
                       "Focus grows towards the selected radius")
                for _ in 0..<hz { expanded.step(dt) }
                var expected = rest
                expected[index] = goal
                expect(radii() == expected && !expanded.live && expanded.pulses.isEmpty,
                       "Selecting a row settles without simulating a connectivity event")
            }
            for target in [PanelStation.link, .campus, .internet, .link] {
                let before = radii()
                detail.activeStation = target
                expanded.aim(detail)
                expect(radii() == before, "Rapid changes retarget from the current focus")
                for _ in 0..<(hz / 12) { expanded.step(dt) }
            }
            detail.activeStation = nil
            detail.reduce = true
            expanded.aim(detail)
            expect(radii() == rest && !expanded.live, "Reduced motion clears focus immediately")
            detail.activeStation = .campus
            expanded.aim(detail)
            expect(expanded.radius(for: .campus) == 4.2 && !expanded.live, "Reduced motion keeps visible selection")
            detail.detailsVisible = false
            expanded.aim(detail)
            expect(radii() == rest, "Hidden details cannot leave a focused marker")
            for position: LinkPresentation.Position in [.disconnected, .network, .campus, .uncertain] {
                let name = "\(position), \(width) pt, \(hz) Hz"
                let offline = LineInput(position: position, tone: .warning, lift: 0, busy: false, width: width)
                var motion = LinkMotion()
                motion.aim(online)
                motion.aim(offline)
                var minX = end
                for _ in 0..<(hz * 2) {
                    motion.step(dt)
                    minX = min(minX, motion.path(end: end).currentPoint.x)
                }
                expect(minX >= 4 && !motion.live, "A falling tip stays on the panel and settles: \(name)")

                motion.aim(online)
                var flashed = false
                var impacted = false
                var furthestX: CGFloat = 0
                var landingError: CGFloat = 0
                for frame in 1...(hz * 2) {
                    motion.step(dt)
                    flashed = flashed || motion.halo > 0
                    let tip = motion.path(end: end).currentPoint
                    furthestX = max(furthestX, tip.x)
                    if motion.pulses.first?.waiting == false { impacted = true }
                    if impacted { landingError = max(landingError, abs(tip.x - stop), abs(tip.y - 20)) }
                    if frame == hz / 10 {
                        expect(abs(motion.endpoint - 0.802403) < 0.00002, "Endpoint colour at 100 ms: \(name)")
                    }
                    if frame == hz / 5 {
                        var reverse = motion
                        var other = offline
                        other.position = position == .campus ? .network : .campus
                        reverse.aim(other)
                        let redirected = reverse.path(end: end).currentPoint
                        expect(hypot(redirected.x - tip.x, redirected.y - tip.y) < 0.001,
                               "Interrupting a return preserves the tip under the new target: \(name)")
                    }
                }
                expect(flashed == (position == .network || position == .campus) && motion.halo == 0,
                       "Recovery feedback expires and is never shown on stale or unattached paths")
                expect(furthestX <= stop + 0.001, "A returning tip never crosses the socket: \(name)")
                expect(impacted && landingError < 0.001, "The wave starts on contact and stays attached: \(name)")
                expect(!motion.live && motion.pulses.isEmpty, "No callbacks after the rebound: \(name)")
            }
        }
    }
}

/// The dot moves in screen coordinates. The line stays in the panel's content
/// space, including when a menu extra sits against either display edge.
func checkMenuLanding(_ expect: (Bool, String) -> Void) {
    typealias Pose = StatusPanelFlight.Pose
    let center = CGPoint(x: -650, y: 1065)
    let mark = StatusMark(symbol: .connected, shape: .resting)
    let start = mark.center(on: center)
    expect(abs(start.x - center.x - 6.6) < 0.001 && start.y == center.y, "Use the dot rather than the image centre")
    let cut = StatusMark(symbol: .cut, shape: .resting).center(on: center)
    expect(cut.x == start.x && abs(cut.y - start.y - 1.7) < 0.001, "Open socket starts at its own height")
    let marks: [LinkPresentation.Symbol] = [.connected, .active, .disconnected, .cut, .unknown]
    let positions: [LinkPresentation.Position] = [.connected, .network, .campus, .disconnected, .uncertain]
    let shapes: [PanelWave.Shape] = [.resting, PanelWave.shape(0), PanelWave.shape(PanelWave.halfCycle)]
    let button = CGPoint(x: 0, y: -19)
    let topLeft = CGPoint(x: button.x - 11, y: button.y - 8)
    func close(_ a: CGPoint, _ b: CGPoint) -> Bool { hypot(a.x - b.x, a.y - b.y) < 0.0001 }
    for symbol in marks {
        for shape in symbol == .active ? shapes : [.resting] {
            let item = StatusMark(symbol: symbol, shape: shape)
            let source = StrandSamples(item.strand)
            let tip = item.strand.currentPoint
            for position in positions {
                var signal = LinkMotion()
                let online = position == .connected
                signal.aim(LineInput(position: position, tone: online ? .normal : .warning,
                                     lift: online ? 1 : 0, busy: symbol == .active, width: 300))
                let target = signal.path(end: 278)
                let socket = CGPoint(x: 278, y: 20)
                let baseline = signal.path(end: 278, timeline: true)
                expect(baseline.currentPoint == CGPoint(x: 273, y: 20) && baseline.boundingBoxOfPath.height == 0,
                       "Timeline breaks close on the same baseline in every connection state")
                let label = "\(symbol) → \(position)"
                func flight(_ pose: Pose, x: CGFloat = 150, depth: CGFloat = 96) -> SignalFlight {
                    SignalFlight(pose: pose, mark: item, source: source, icon: topLeft,
                                 origin: CGPoint(x: -x * pose.scale, y: (depth - 20) * pose.scale), ink: .black)
                }
                let first = flight(.closed)
                let firstPath = first.unfold(target)
                expect(close(firstPath.currentPoint, CGPoint(x: topLeft.x + tip.x, y: topLeft.y + tip.y)) &&
                       close(first.socket(socket), CGPoint(x: topLeft.x + item.center.x, y: topLeft.y + item.center.y)),
                       "The stroke and the disk start at their own menu positions: \(label)")
                let middle = Pose(extent: 0.56, opacity: 0.9, content: 0.55)
                let mid = flight(middle)
                let midPath = mid.unfold(target)
                let root = StrandSamples(midPath).point(0)
                expect(root.x < -50 && mid.socket(socket).x > 40 && midPath.boundingBoxOfPath.width > 12.5,
                       "The strand spreads left while the socket travels right: \(label)")
                let last = flight(.open)
                let lastPath = last.unfold(target)
                let expected = CGPoint(x: -150 + target.currentPoint.x, y: 76 + target.currentPoint.y)
                expect(close(StrandSamples(lastPath).point(0), CGPoint(x: -150, y: 96)) &&
                       close(lastPath.currentPoint, expected) && close(last.socket(socket), CGPoint(x: 128, y: 96)),
                       "The left root, moving tip and right socket reach their own anchors: \(label)")
                if !online {
                    expect(mid.socket(socket).x - midPath.currentPoint.x > 16 &&
                           last.socket(socket).x - expected.x > 40,
                           "The loose tip must separate from the circle before landing: \(label)")
                }
                for delta: CGFloat in [-0.00001, 0, 0.00001] {
                    let pose = Pose(extent: Pose.contact + delta, opacity: 1, content: 1)
                    let frame = flight(pose)
                    let path = frame.unfold(target)
                    expect(close(path.currentPoint, CGPoint(x: expected.x * pose.scale, y: expected.y * pose.scale)),
                           "The rendered tip stays continuous during handoff: \(label)")
                }
                let reverse = StatusPanelFlight(opening: false, from: middle)
                let reversed = flight(reverse.sample(0))
                expect(reversed.unfold(target) == midPath && reversed.socket(socket) == mid.socket(socket),
                       "Reversal preserves the whole geometry: \(label)")
            }
        }
    }
    for hz in [60, 120] {
        for opening in [true, false] {
            let path = StatusPanelFlight(opening: opening, from: opening ? .closed : .open)
            let poses = (0...Int(ceil(path.duration * Double(hz)))).map { path.sample(Double($0) / Double(hz)) }
            let quiet = CGMutablePath()
            quiet.move(to: CGPoint(x: 0, y: 20))
            quiet.addLine(to: CGPoint(x: 273, y: 20))
            let resting = StrandSamples(mark.strand)
            // Measure the path itself, not just the endpoint. At icon size the
            // remaining bend must be subpixel before the menu reclaims it.
            var residual: CGFloat = 0, peak: CGFloat = 0
            for frame in poses {
                let strip = CGPoint(x: -150 * frame.scale, y: 76 * frame.scale - 19 * frame.lift)
                let flight = SignalFlight(pose: frame, mark: mark, source: resting,
                                          icon: topLeft, origin: strip, ink: .black)
                let box = flight.unfold(quiet).boundingBoxOfPath
                if box.width <= 18 { residual = max(residual, box.height) }
                peak = max(peak, box.height)
            }
            expect(residual < 0.8 && peak > 2, "Visible stretch unwinds before the short stroke reaches the menu")
            expect(poses.allSatisfy { $0.travel < 1 || $0.lift == 0 }, "Finish vertical drift before contact")
            let tail = path.sample(path.duration - 1 / Double(hz))
            expect(abs(tail.scale - (opening ? Pose.open : Pose.closed).scale) * 300 < 0.25,
                   "No final width snap at the display boundary")
            let overlap = poses.filter { $0.travel == 1 && $0.carrying }
            expect(Double(overlap.count) / Double(hz) >= 0.05, "Transfer tracks the scaled line for several frames")
            expect(poses.allSatisfy { $0.travel == 1 || $0.carrying }, "One layer owns both travelling parts")
            expect(poses.allSatisfy { $0.carrying || $0.menuInk == 0 }, "No delayed duplicate mark")
            expect(poses.allSatisfy { $0.travel >= 0.7 || $0.textOpacity == 0 }, "No text beneath the departing mark")
            for left: CGFloat in [6, 150, 294] {
                for depth: CGFloat in [79, 96, 137] {
                    var transfers = 0
                    var carriedByPanel = !opening
                    var aligned = true
                    let bounds = CGRect(x: -left, y: 0, width: 300, height: 408)
                    for pose in poses {
                        let strip = CGPoint(x: -left * pose.scale, y: (depth - 20) * pose.scale)
                        let flight = SignalFlight(pose: pose, mark: mark, source: StrandSamples(mark.strand),
                                                  icon: topLeft, origin: strip, ink: .black)
                        let socket = CGPoint(x: 278, y: 20)
                        let current = flight.fits(in: bounds, end: socket)
                        if current != carriedByPanel { transfers += 1 }
                        carriedByPanel = current
                        let drawn = flight.socket(socket)
                        if pose.travel == 1 {
                            let actual = CGPoint(x: (278 - left) * pose.scale, y: depth * pose.scale)
                            aligned = aligned && current && close(actual, drawn)
                        }
                        if drawn.y < button.y - 1e-9 || drawn.y > depth * pose.scale + 1e-9 { aligned = false }
                    }
                    expect(aligned && transfers == 1, "Both parts enter the panel compositor once at either screen edge")
                }
            }
        }
    }
    var line = LinkMotion()
    let online = LineInput(position: .connected, tone: .normal, lift: 1, busy: false, width: 300)
    line.aim(online)
    line.receiveMark()
    line.receiveMark()
    expect(line.pulses.count == 1 && line.input == online, "One contact, no status change or extra check")
    for _ in 0..<120 { line.step(1.0 / 60) }
    expect(!line.live, "The contact does not keep a display link running")
    for variant in 0..<5 {
        var input = online
        switch variant {
        case 0: input.visible = false
        case 1: input.reduce = true
        case 2: input.gaps = []
        case 3: input.busy = true
        default: input.position = .disconnected
        }
        var still = LinkMotion()
        still.aim(input)
        still.receiveMark()
        expect(still.pulses.isEmpty, "No artificial bounce on inactive, busy or disconnected lines")
    }
}
