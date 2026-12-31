import AppKit
import SwiftUI
import Foundation

private actor PanelFixture: ConnectionService {
    func setExpectedPhysicalRoute(_ route: CampusPhysicalRoute?) async -> Bool {
        route == nil || route?.identity == "fixture-router"
    }
    var result = ConnectivityReport(apple: true, microsoft: true)
    private var probes = 0
    private var discoveries = 0
    var logins = 0
    var requests: (probes: Int, discoveries: Int, logins: Int) { (probes, discoveries, logins) }
    var afterLogin: ConnectivityReport?
    func verifyAfterLogin(_ value: ConnectivityReport) { afterLogin = value }
    private var gate: CheckedContinuation<Void, Never>?
    private var shouldPause = false
    private var pauseService = false
    func pauseDiscovery() { pauseService = true }
    var waiting: Bool { gate != nil }

    func serve(_ value: ConnectivityReport, pause: Bool = false) {
        result = value
        shouldPause = pause
    }
    func release() { gate?.resume(); gate = nil }
    func probe() async -> ConnectivityReport {
        probes += 1
        let reply = result
        if shouldPause {
            shouldPause = false
            await withCheckedContinuation { gate = $0 }
        }
        return reply
    }
    func confirmedCampusArea(area: CampusArea) async -> CampusArea? {
        discoveries += 1
        if pauseService {
            pauseService = false
            await withCheckedContinuation { gate = $0 }
        }
        return .teaching
    }
    func login(credentials: Credentials, area: CampusArea) async throws -> String {
        logins += 1
        if let afterLogin { serve(afterLogin, pause: true) }
        return "fixture"
    }
}

@main @MainActor
struct PanelModelTests {
    private static var checks = 0
    private static let anchor = Date(timeIntervalSince1970: 1_700_000_000)
    private static let online = ConnectivityReport(apple: true, microsoft: true)
    private static let portal = ConnectivityReport(
        appleResult: .init(state: .timeout, elapsed: 1), microsoftResult: .init(state: .redirect, elapsed: 0.1), mode: .complete)
    private static func expect(_ condition: Bool, _ name: String) {
        precondition(condition, name)
        checks += 1
    }

    private static func settle(line: UInt = #line, _ ready: () async -> Bool) async {
        let deadline = ContinuousClock.now.advanced(by: .seconds(8))
        while !(await ready()) {
            precondition(ContinuousClock.now < deadline, "Isolated operation failed to settle at line \(line)")
            await Task.yield()
        }
    }

    private static func timeline() {
        let cancelled = ConnectivityReport(appleResult: .init(state: .cancelled, elapsed: 0),
            microsoftResult: .init(state: .cancelled, elapsed: 0), mode: .complete)
        func sample(_ report: ConnectivityReport, _ seconds: Double) -> ConnectionSample {
            ConnectionSample(report: report, interface: "fixture", date: anchor.addingTimeInterval(seconds))
        }
        let observations = [sample(portal, -86401), sample(online, -82000), sample(portal, -1400),
                            sample(cancelled, -1390), sample(portal, -1360), sample(online, -1260),
                            sample(portal, -1250), sample(portal, -500), sample(cancelled, -400),
                            sample(online, -20), sample(portal, 42)]
        let line = PanelTimeline(observations, now: anchor)
        expect(line.points.count == 9, "Include only recent observations")
        expect(line.gaps.count == 3, "Recovery or a long gap splits incidents")
        expect(line.gaps[0].samples.count == 2 && line.gaps[0].recovery?.id == observations[5].id, "Interrupted probes cannot confirm recovery")
        expect(line.gaps[1].recovery == nil && line.gaps[2].recovery != nil, "Leave unknown intervals unknown")
        expect(line.nearest(to: 0, width: 300)?.sample.id == observations[1].id, "Start of the line")
        expect(line.nearest(to: 300, width: 300)?.sample.id == observations[9].id, "End of the line")
        expect(line.points[1].fraction < 0.5, "Compress long observation intervals")
        expect(PanelTimeline().nearest(to: 0, width: 0) == nil, "An empty history has no invented sample")
        let strip = CGSize(width: 300, height: 40)
        var dense = (0...40).map { sample($0 == 20 ? portal : online, Double($0 - 40)) }
        let isolated = PanelTimeline(dense, now: anchor)
        let nearRecovery = CGPoint(x: 143, y: 20)
        expect(isolated.nearest(to: nearRecovery.x, width: strip.width)?.sample.id == dense[21].id,
               "A successful sample can lie inside the adjacent incident's hit area")
        let target = isolated.hit(at: nearRecovery, in: strip)
        expect(target?.gap == dense[20].id && target?.preview.sample.id == dense[20].id,
               "Preview and release agree across the 12 pt assist area")
        let outside = isolated.hit(at: CGPoint(x: 148, y: 20), in: strip)
        expect(outside?.gap == nil && outside?.preview.sample.id == dense[22].id,
               "Outside the notch, preview the nearest check without opening an incident")
        expect(isolated.hit(at: CGPoint(x: 136, y: -1), in: strip) == nil &&
               PanelTimeline().hit(at: nearRecovery, in: strip) == nil, "Leaving the strip or clearing history cancels the target")
        dense[22] = sample(portal, -18)
        let adjacent = PanelTimeline(dense, now: anchor)
        expect(adjacent.hit(at: nearRecovery, in: strip)?.gap == dense[22].id &&
               adjacent.hit(at: nearRecovery, in: strip)?.preview.sample.id == dense[22].id,
               "Overlapping assist areas choose the closer notch for both operations")
        let span = PanelTimeline([sample(online, -40), sample(portal, -30), sample(cancelled, -20),
                                  sample(portal, -10), sample(online, 0)], now: anchor)
        let middle = span.hit(at: CGPoint(x: 136, y: 20), in: strip)
        expect(middle?.gap == span.gaps[0].id && middle?.preview.sample.id == span.gaps[0].id &&
               middle?.preview.fraction == 0.5, "A cancelled check within an incident cannot replace its preview")
        let session = PanelSession(AppModel(client: PanelFixture(), isolated: true, now: { anchor }))
        let initial = session.rows(for: line)
        expect(initial.items.count == 3, "Show incidents initially")
        session.history.filter = .samples
        expect(session.rows(for: line).items.count == line.points.count, "Filter invalidates cached rows")
        session.history.query = "不存在的记录"
        expect(session.rows(for: line).items.isEmpty, "Search filters the rows")
        session.history.jump(to: line.gaps[0].id)
        expect(session.history.selected == line.gaps[0].id && session.history.filter == .incidents && session.history.query.isEmpty,
               "Jump from the line clears the filter")
        session.history.filter = .events
        session.model.events = [ConnectionEvent(date: anchor, message: "new event")]
        expect(session.rows(for: line).items.count == 1, "New log entry while viewing")
        session.model.events[0] = ConnectionEvent(date: anchor, message: "replaced event")
        expect(session.rows(for: line).items.first?.title == "replaced event", "Same-count replace invalidates cached text")
        // Revisit all three lists at the storage limit, including a match far
        // outside the viewport. Only view construction should be lazy.
        let full = (0..<360).map { sample($0.isMultiple(of: 2) ? portal : online, Double($0 - 360)) }
        let timeline = PanelTimeline(full, now: anchor)
        session.model.events = (0..<300).map { ConnectionEvent(date: anchor.addingTimeInterval(-Double($0)), message: "fixture-\($0)") }
        for _ in 0..<3 {
            for (filter, count) in [(PanelFilter.incidents, 180), (.samples, 360), (.events, 300)] {
                session.history.filter = filter
                let all = session.rows(for: timeline).items
                expect(all.count == count && Set(all.map(\.id)).count == count, "Full filter keeps every distinct row")
                expect(all.first?.day != nil, "First visible result carries a date")
            }
        }
        session.history.query = "fixture-299"
        let result = session.rows(for: timeline).items
        expect(result.count == 1 && result.first?.day != nil && result.first?.id == session.model.events.last?.id,
               "The oldest matching event is searchable and grouped")
        session.history.query = ""
        session.history.filter = .samples
        session.model.events[299] = ConnectionEvent(date: anchor, message: "revised event")
        _ = session.rows(for: timeline)
        session.history.filter = .events
        expect(session.rows(for: timeline).items.last?.title == "revised event", "A hidden list is invalidated on replacement")
        session.history.filter = .samples
        expect(session.rows(for: line).items.count == line.points.count, "Changing observations invalidates samples")
        historySearch()
        session.switchSection(.details)
        session.show(.campus)
        session.showForm(.correct)
        session.draft.account = "fixture-draft"
        session.show(.campus)
        expect(session.form == nil && session.lower == .details && session.station == .campus &&
               session.draft.account == "fixture-draft", "A station click reveals details without discarding edits")
    }
    private static func historySearch() {
        let calendar = Calendar.current
        let noon = calendar.date(bySettingHour: 12, minute: 0, second: 0, of: anchor)!
        let prior = calendar.date(byAdding: .day, value: -1, to: noon)!
        var now = noon
        let session = PanelSession(AppModel(client: PanelFixture(), isolated: true, now: { now }))
        let history = session.history
        let failed = ConnectionSample(report: portal, interface: "Wi-Fi en0", date: noon.addingTimeInterval(-120))
        let recovered = ConnectionSample(report: online, interface: "Wi-Fi en0", date: noon)
        let dual = ConnectionSample(report: online, interface: "Wi-Fi en0 · 有线 en5", date: noon)
        expect(dual.panelDetails.contains("Wi-Fi en0、有线 en5") && !dual.panelDetails.contains("·"),
               "History detail formats a dual connection without altering the sample")
        let line = PanelTimeline([failed, recovered], now: noon)
        let eventID = UUID()
        session.model.events = [
            ConnectionEvent(date: noon, message: "skip"),
            ConnectionEvent(id: eventID, date: noon.addingTimeInterval(-30), message: "find today"),
            ConnectionEvent(date: noon.addingTimeInterval(-60), message: "find again"),
            ConnectionEvent(date: prior, message: "skip"),
            ConnectionEvent(date: prior.addingTimeInterval(-30), message: "find yesterday")
        ]
        history.filter = .events
        history.query = "  FiNd  "
        let results = session.rows(for: line).items
        expect(results.map(\.day) == [PanelTime.day(noon, now: now), nil, PanelTime.day(prior, now: now)],
               "Only the first match on each day keeps the day heading")
        history.query = " \t\n "
        let all = session.rows(for: line).items
        expect(all.count == 5 && all[0].day != nil && all[1].day == nil, "Blank search restores the original headings")
        history.query = "no-rows-here"
        let miss = session.rows(for: line)
        expect(miss.items.isEmpty && miss.isSearchMiss && miss.fillsViewport(100) && !miss.fillsViewport(264),
               "Searching preserves the full viewport only for a list long enough to fill it")
        history.query = ""
        let restored = session.rows(for: line)
        expect(!restored.isSearchMiss && restored.items == all, "Clearing a miss restores order and headings")
        history.query = "find today"
        expect(session.rows(for: PanelTimeline()).items.first?.id == eventID, "Events do not depend on probe retention")
        now = calendar.date(byAdding: .day, value: 1, to: noon)!
        expect(session.rows(for: line).items.first?.day == PanelTime.day(noon, now: now), "A day change refreshes search headings")
        history.filter = .incidents
        expect(session.rows(for: line).items.first?.id == failed.id, "Incident search includes matching events")
        session.model.events[1] = ConnectionEvent(id: eventID, date: noon.addingTimeInterval(-30), message: "replacement")
        expect(session.rows(for: line).items.isEmpty, "An event edited in place invalidates incident search")
        history.filter = .events
        expect(session.rows(for: line).items.isEmpty, "Same-id text changes invalidate a hidden result")
        history.filter = .incidents
        history.query = "replacement"
        expect(session.rows(for: line).items.first?.id == failed.id, "Updated text is searchable in the recovered gap")
        let ongoing = PanelTimeline([failed], now: noon)
        expect(session.rows(for: ongoing).items.isEmpty, "A changed recovery boundary refreshes the same incident")
        history.filter = .samples
        history.query = "Wi-Fi"
        expect(session.rows(for: line).items.count == 2, "An all-match query retains each sample")
        let encoded = try! JSONEncoder().encode(failed)
        var fields = try! JSONSerialization.jsonObject(with: encoded) as! [String: Any]
        fields["interface"] = "有线 en1"
        let revised = try! JSONDecoder().decode(ConnectionSample.self, from: JSONSerialization.data(withJSONObject: fields))
        let changed = PanelTimeline([revised, recovered], now: noon)
        expect(session.rows(for: changed).items.map(\.id) == [recovered.id], "A sample edited in place invalidates its search fields")
    }

    private static func ordinaryRouter() async {
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
        let descriptor = NetworkDescriptor(kind: "wifi", raw: [
            "gw": "a4:5e:60:93:19:01", "gwip": "192.0.2.1", "net": "192.0.2.0/24",
            "dhcp": "192.0.2.2", "dns": "192.0.2.53"
        ])
        let route = CampusPhysicalRoute(interfaceName: "en0", interfaceIndex: 1,
            addresses: ["192.0.2.11"], dnsServers: ["192.0.2.53"], identity: "fixture-router",
            serviceID: "fake-service", descriptor: descriptor, isSystemPrimary: true)
        model.setMonitoringMode(.recover)
        model.receivePath(usable: true, interfaces: "Wi-Fi", identity: NetworkIdentity(fingerprint: "router"),
            descriptors: [descriptor], authenticationRoute: route, requiresPhysicalBinding: true)
        await model.runAutomaticCycle()
        let session = PanelSession(model)
        expect(session.enabled && model.requiresNetworkConfirmation && !model.currentNetworkAuthorized,
               "The global switch does not grant a new router access to credentials")
        expect(session.reading.position == .connected && session.reading.subtitle == model.panelNetworkName,
               "An online router shows the network name without a conflicting switch description")
        await service.serve(portal)
        await model.runAutomaticCycle()
        await model.runAutomaticCycle()
        expect(await service.logins == 0, "A new router cannot sign in without permission")
    }

    private static func permitOnlyThisAttachment() async {
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true)
        let session = PanelSession(model)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "one"),
                          connectedPhysicalLabels: ["Wi-Fi", "Ethernet"], sessionOnlyTrust: true)
        expect(session.addNetworkAction == .once, "A session-only attachment cannot offer persistent memory")
        let revision = model.networkRevision
        session.addNetwork(.allow, revision: revision)
        expect(!model.currentNetworkAuthorized && !model.networkRemembered, "Reject a different permission from an old control")
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "two"),
                          connectedPhysicalLabels: ["Wi-Fi", "Ethernet"], sessionOnlyTrust: true)
        session.addNetwork(.once, revision: revision)
        expect(!model.currentNetworkAuthorized, "A new connection cannot inherit a pending decision")
        session.addNetwork(.once, revision: model.networkRevision)
        await settle { !model.networkDecisionPending }
        expect(model.currentNetworkAuthorized && !model.networkRemembered && session.addNetworkAction == nil, "Temporary permission stays temporary")
        session.visible = true
        guard let trust = model.sessionTrust, let stale = session.revokeApproval(trust) else {
            fatalError("A temporary grant can be withdrawn")
        }
        expect(!trust.remembered, "Temporary access uses the re-confirmation prompt")
        session.visible = false
        session.visible = true
        stale()
        expect(model.currentNetworkAuthorized, "Reopening invalidates a sheet from a closed panel")
        let old = session.revokeApproval(trust)
        session.revokeApproval(trust)?()
        expect(!model.currentNetworkAuthorized && model.sessionTrust == nil && session.addNetworkAction == .once,
               "Removing temporary access restores the choice without disconnecting")
        session.addNetwork(.once, revision: model.networkRevision)
        await settle { !model.networkDecisionPending }
        old?()
        expect(model.currentNetworkAuthorized && session.revokeApproval(trust) == nil,
               "A prior approval cannot remove a new grant on the same connection")
        let switched = session.revokeApproval(model.sessionTrust!)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "three"),
                          connectedPhysicalLabels: ["Wi-Fi", "Ethernet"], sessionOnlyTrust: true)
        session.addNetwork(.once, revision: model.networkRevision)
        await settle { !model.networkDecisionPending }
        switched?()
        expect(model.currentNetworkAuthorized, "A pending revocation cannot follow a network change")
        model.receivePath(usable: false, interfaces: "", identity: nil, linkActive: false)
        expect(!model.currentNetworkAuthorized && session.addNetworkAction == nil, "Disconnect releases session-only permission")
        expect(await service.logins == 0, "Network preferences cannot submit credentials")
    }

    private static func notifications() {
        let active = LinkPresentation(title: "", subtitle: "", actions: [.cancel])
        let failure = LinkPresentation(title: "private", subtitle: "network", actions: [.update], position: .campus)
        let normal = LinkPresentation(title: "", subtitle: "")
        var gate = PanelNoticeGate()
        func step(_ state: LinkPresentation, _ time: TimeInterval, revision: UInt = 1,
                  visible: Bool = false, enabled: Bool = true) -> PanelNoticeGate.Decision {
            gate.evaluate(state, visible: visible, enabled: enabled, automatic: state.isActive,
                          revision: revision, busy: state.isActive, uptime: time)
        }
        let notice = PanelNoticeGate.Decision.send(SharedCopy.t("workspace.panel.rejectedMessage"))
        expect(step(failure, 0) == .none, "No alert from stale or manually obtained state")
        expect(step(active, 1) == .none && step(failure, 2) == notice, "Background issue uses only a fixed message")
        expect(step(active, 304) == .none && step(failure, 305) == .none, "No repeat for unresolved issue")
        expect(step(normal, 306) == .clear, "Recovery withdraws notice")
        expect(step(active, 307) == .none && step(failure, 308) == notice, "New failure after recovery")
        expect(step(failure, 309, visible: true) == .clear, "Opening withdraws notice")
        expect(step(active, 310) == .none && step(failure, 311) == .none, "Short throttle across openings")
        expect(step(active, 710) == .none && step(failure, 711, revision: 2) == .none, "Changed connection invalidates pending issue")
        expect(step(active, 712) == .none && step(failure, 713, enabled: false) == .none, "Disabled switch stays quiet")
        expect(step(active, 714) == .none && step(failure, 715, visible: true) == .none, "Visible panel stays quiet")
        expect(step(active, 716) == .none && step(failure, 717) == notice && step(failure, 718, revision: 3) == .clear,
               "Changed connection withdraws old notice")
    }

    private static func checkFlightGeometry() {
        let reveal = StatusPanelFlight(opening: true, from: .closed)
        let poses = (0...120).map { reveal.sample(Double($0) * reveal.duration / 120) }
        expect(!poses[0].acceptsPointer && poses.last?.acceptsPointer == true, "Only a revealed panel accepts pointer actions")
        expect(poses.allSatisfy { $0.acceptsPointer == ($0.extent >= 0.9) },
               "Hidden controls do not intercept presses at their final coordinates")
        let frame = NSRect(x: 40, y: 60, width: 300, height: 141)
        let panel = ConnectionPanel(contentRect: frame, styleMask: .borderless, backing: .buffered, defer: false)
        let surface = StatusPanelSurface(frame: NSRect(origin: .zero, size: frame.size), content: NSView())
        panel.contentView = surface
        let original = panel.frame
        let document = surface.subviews.first?.frame
        for height: CGFloat in [19, 19, 24, 0, 19, 0] {
            surface.setHeadroom(height)
            expect(panel.frame.minY == original.minY && panel.frame.height == original.height + height &&
                   panel.inTransit == (height > 0) && surface.subviews.first?.frame == document,
                   "Return and reversal preserve the document and reserve only the requested height")
        }
    }

    /// Read the same AppKit attributes a screen reader queries. Selectable
    /// values must not ask the hosting grid for their own label recursively.
    private static func checkComparisonAccessibility() async {
        let app = NSApplication.shared
        app.setActivationPolicy(.prohibited)
        app.finishLaunching()
        checkFlightGeometry()
        // Turn on SwiftUI's accessibility tree only for this test process.
        // AppKit has no typed setter for the enhanced UI attribute.
        app.accessibilitySetValue(true, forAttribute: .init(rawValue: "AXEnhancedUserInterface"))
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "current"))
        let session = PanelSession(model)
        session.detached = true
        session.appear(refresh: false)
        session.show(.campus)
        expect(session.lower == .details && session.station == .campus, "Open the selected station")
        session.show(.campus)
        expect(session.lower == .details && session.station == nil, "Collapse without closing the other station headers")
        session.show(.internet)
        expect(session.station == .internet, "Select the Internet comparison")
        let window = NSWindow(contentRect: NSRect(x: 0, y: 0, width: 680, height: 480),
                              styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        defer { window.close() }
        let host = NSHostingView(rootView: MenuBarPanel(session))
        window.contentView = host
        window.alphaValue = 0
        window.ignoresMouseEvents = true
        window.orderBack(nil)
        var visited = Set<ObjectIdentifier>()
        var values = [String]()
        var lineRole: NSAccessibility.Role?
        func read(_ node: Any) {
            // SwiftUI also provides virtual accessibility children. They respond
            // to the AppKit selectors without adopting NSAccessibilityProtocol.
            guard let object = node as? NSObject, visited.insert(ObjectIdentifier(object)).inserted else { return }
            guard let element = object as? any NSAccessibilityProtocol else {
                let child: AnyObject = object
                if child.accessibilityIdentifier?() == "panel.line" { lineRole = child.accessibilityRole?() }
                for nested in child.accessibilityChildren?() ?? [] { read(nested) }
                return
            }
            if element.accessibilityRole() == .staticText, let text = element.accessibilityValue() as? String {
                values.append(text)
            }
            _ = element.accessibilityLabel()
            if element.accessibilityIdentifier() == "panel.line" { lineRole = element.accessibilityRole() }
            for child in element.accessibilityChildren() ?? [] { read(child) }
            if let parent = node as? NSView { parent.subviews.forEach(read) }
        }
        func readValues() -> [String] {
            visited.removeAll()
            values.removeAll()
            lineRole = nil
            host.layoutSubtreeIfNeeded()
            read(host)
            return values
        }
        var previous: String?
        for width in [300, 680, 560] {
            window.setContentSize(NSSize(width: width, height: 480))
            for seconds in [0.082, 0.104] {
                let endpoint = ConnectivityEndpointResult(state: .success, elapsed: seconds)
                await service.serve(ConnectivityReport(appleResult: endpoint, microsoftResult: endpoint, mode: .complete))
                model.checkCompletelyOnce()
                await settle { !model.busy }
                await settle {
                    if readValues().contains(endpoint.panelValue) { return true }
                    try? await Task.sleep(for: .milliseconds(10))
                    return false
                }
                let current = readValues()
                expect(current.contains(endpoint.panelValue), "Selectable measurements are readable at each width")
                if let previous {
                    expect(!current.contains(previous), "Old measurements cannot survive in accessibility text")
                }
                previous = endpoint.panelValue
            }
        }
        session.switchSection(nil)
        await settle {
            _ = readValues()
            if lineRole == .button { return true }
            try? await Task.sleep(for: .milliseconds(10))
            return false
        }
        expect(lineRole == .button, "A usable connection exposes the line check action")
        model.receivePath(usable: false, interfaces: "", linkActive: false)
        await settle {
            _ = readValues()
            if lineRole == .staticText { return true }
            try? await Task.sleep(for: .milliseconds(10))
            return false
        }
        expect(lineRole == .staticText, "No inert line button when the machine has no path")
    }

    // No application activation or real focus change. Only this fixture's
    // window indicates which editor is allowed to accept a reveal action.
    private final class EditorWindow: NSWindow {
        var fixtureIsKey = false
        override var isKeyWindow: Bool { fixtureIsKey }
    }

    private static func checkPasswordEditors() async {
        let draft = AccountDraft()
        draft.password = "demo-only"
        func editor(inline: Bool) -> EditorWindow {
            let window = EditorWindow(contentRect: NSRect(x: 0, y: 0, width: 250, height: 52),
                                      styleMask: [.titled], backing: .buffered, defer: false)
            window.isReleasedWhenClosed = false
            window.ignoresMouseEvents = true
            window.alphaValue = 0
            window.contentView = NSHostingView(rootView: PasswordEntry(draft: draft, inline: inline).padding(8))
            window.orderBack(nil)
            return window
        }

        func revealButton(_ node: Any) -> AnyObject? {
            guard let view = node as? NSObject else { return nil }
            let item: AnyObject = view
            if item.accessibilityIdentifier?() == "account.reveal" { return item }
            for child in item.accessibilityChildren?() ?? [] {
                if let button = revealButton(child) { return button }
            }
            return nil
        }
        func editors(_ view: NSView) -> [NSTextField] {
            let fields = (view as? NSTextField).map { [$0] } ?? []
            return fields + view.subviews.flatMap(editors)
        }
        let panel = editor(inline: true), settings = editor(inline: false)
        defer { panel.close(); settings.close() }
        let a = panel.contentView!, b = settings.contentView!
        func masked(_ root: NSView) -> Bool {
            let fields = editors(root)
            return !fields.isEmpty && fields.allSatisfy { $0 is NSSecureTextField }
        }
        await settle {
            a.layoutSubtreeIfNeeded()
            b.layoutSubtreeIfNeeded()
            if masked(a), masked(b), revealButton(b) != nil { return true }
            try? await Task.sleep(for: .milliseconds(10))
            return false
        }
        expect(revealButton(b)?.accessibilityPerformPress?() == true && !draft.revealed,
               "A background editor cannot reveal the shared draft")
        settings.fixtureIsKey = true
        expect(revealButton(b)?.accessibilityPerformPress?() == true, "The active editor has a reveal action")
        await settle {
            if editors(b).contains(where: { !($0 is NSSecureTextField) && $0.stringValue == draft.password }) { return true }
            try? await Task.sleep(for: .milliseconds(10))
            return false
        }
        expect(masked(a) && draft.revealed, "Revealing in settings keeps the detached panel secure")
        settings.fixtureIsKey = false
        NotificationCenter.default.post(name: NSWindow.didResignKeyNotification, object: settings)
        await settle {
            if masked(b) { return true }
            try? await Task.sleep(for: .milliseconds(10))
            return false
        }
        expect(!draft.revealed && masked(a) && masked(b), "Leaving the active window masks both editors")
    }

    private static func checkDisconnectedActions() {
        let model = AppModel(client: PanelFixture(), isolated: true)
        let session = PanelSession(model)
        model.receivePath(usable: false, interfaces: "", linkActive: false)
        let wifi = model.wifiRecovery
        expect(session.reading.actions == [.wireless], "A new device can open Wi-Fi settings without a remembered target")
        let network = WiFiRecoveryNetwork(id: "selected", ssid: "Example", displayName: "Example",
                                          validThrough: Date.distantFuture.timeIntervalSince1970)
        wifi.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [network])
        wifi.setAutoJoinEnabled(true)
        wifi.applyPermissionStatus(.denied)
        expect(session.reading.actions == [.location], "Location access can be fixed when disconnected")
        wifi.applyPermissionStatus(.authorized)
        wifi.setNetworkSelected(network.id, selected: false)
        expect(session.reading.actions == [.account] && session.reading.subtitle == wifi.displayStatus,
               "No selected target opens selection settings rather than an ineffective retry")
        wifi.setNetworkSelected(network.id, selected: true)
        expect(wifi.status == .paused && session.reading.actions == [.account], "A paused search has a settings action")
        session.appear(refresh: false)
        let before = session.reading
        wifi.setPowerOnWhenDisconnected(true)
        wifi.setAutoJoinEnabled(false)
        expect(wifi.powerOnWhenDisconnected && session.canEditWiFiPower,
               "Turning off search must leave the existing power permission revocable")
        wifi.setPowerOnWhenDisconnected(false)
        expect(!wifi.powerOnWhenDisconnected && !session.canEditWiFiPower && !wifi.autoJoinEnabled,
               "Revoking power permission does not restart search or offer a new grant")
        session.perform(.retryFind, from: before, revision: model.networkRevision)
        expect(!wifi.autoJoinEnabled && !wifi.canRetrySelectedNetworks, "A stale action cannot change the search preference")
        let readOnlyModel = AppModel(client: PanelFixture(), isolated: true, readOnly: true)
        readOnlyModel.receivePath(usable: false, interfaces: "", linkActive: false)
        let reader = PanelSession(readOnlyModel)
        reader.findWiFi()
        expect(reader.reading.actions == [.wireless] && !readOnlyModel.wifiRecovery.autoJoinEnabled,
               "Read-only mode does not offer recovery or edit its preferences")
    }

    // Capture the first layout without sleeping for a transition to finish.
    // Sample only the title band, independent of screen scale or font.
    private static func checkPreferenceTransitions() {
        for scale: CGFloat in [1, 2] {
            for height: CGFloat in [272.5, 321.5, 337, 337.1, 357] {
                let viewport = PanelScroll<EmptyView>.viewportHeight(content: height, limit: 510, fill: false, scale: scale)
                expect(viewport >= height + 0.1 && viewport <= ceil(height) + 1,
                       "A fitting tab includes fractional clip insets without a spare row")
            }
            for height: CGFloat in [0, 510, 794] {
                expect(PanelScroll<EmptyView>.viewportHeight(content: height, limit: 510, fill: false, scale: scale) == 510,
                       "Provisional and overflowing panes respect the scroll limit")
            }
            expect(PanelScroll<EmptyView>.viewportHeight(content: 79, limit: 264, fill: true, scale: scale) == 264,
                   "Fixed-height history keeps its allocated space")
        }
        let session = PanelSession(AppModel(client: PanelFixture(), isolated: true))
        let prefs = session.preferences
        let initialBookmark = prefs.bookmark
        prefs.websiteInput = "example.org"
        session.draft.account = "fixture"
        let root = PanelUtilityView(session: session, utility: .preferences) { _, _ in }
        let host = NSHostingView(rootView: root.frame(width: 460, height: 600))
        host.frame = NSRect(x: 0, y: 0, width: 460, height: 600)
        let window = NSWindow(contentRect: host.frame, styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false
        window.contentView = host
        window.alphaValue = 0
        window.ignoresMouseEvents = true
        window.orderBack(nil)
        defer { window.close() }
        func titleContrast() -> CGFloat {
            host.layoutSubtreeIfNeeded()
            let band = NSRect(x: 192, y: host.isFlipped ? 10 : host.bounds.height - 31, width: 76, height: 21)
            guard let image = host.bitmapImageRepForCachingDisplay(in: band) else { return 0 }
            host.cacheDisplay(in: band, to: image)
            var low: CGFloat = 1, high: CGFloat = 0
            for y in 0..<image.pixelsHigh {
                for x in 0..<image.pixelsWide {
                    guard let value = image.colorAt(x: x, y: y)?.usingColorSpace(.deviceGray)?.whiteComponent else { continue }
                    low = min(low, value)
                    high = max(high, value)
                }
            }
            return high - low
        }
        let baseline = titleContrast()
        expect(baseline > 0.35, "The settings title is visible from its first layout")
        for tab in [PreferencePane.probe, .general, .account, .general, .general, .account] {
            prefs.tab = tab
            expect(titleContrast() >= baseline * 0.8, "The title remains legible while changing tabs")
            expect((prefs.bookmark === initialBookmark) == (tab == .account), "Each pane retains its own scroll position")
        }
        expect(prefs.websiteInput == "example.org" && session.draft.account == "fixture", "Switches preserve both drafts")
    }

    private static func checkNetworkNames() throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let file = root.appendingPathComponent("network-memory.json")
        let a = "0011223344556677", b = "0011223344556688", c = "0011223344556699"
        var memory = NetworkMemory(salt: "00112233445566778899aabbccddeeff")
        for (n, id) in [a, b, c].enumerated() {
            let descriptor = NetworkDescriptor(kind: "ethernet", raw: [
                "gw": "02:00:00:00:ab:0\(n)", "gwip": "192.0.2.\(n + 1)", "net": "192.0.2.0/24"
            ])
            _ = memory.remember(descriptor, area: "teaching", proofTeaching: true, proofDormitory: false,
                                now: Date(), newID: id)
        }
        try NetworkMemoryFile.write(memory.encoded(), to: file)
        let model = AppModel(client: PanelFixture(), isolated: true, memoryStore: file)
        let session = PanelSession(model)
        let state = session.preferences
        expect(model.rememberedNetworks.count == 3 && model.renameRememberedNetwork(id: b, name: "Library"),
               "Independent remembered networks for the rename test")
        state.beginRename(a)
        expect(!state.hasNetworkNameChanges, "Opening an editor does not create unsaved input")
        expect(session.readyToInstall && !session.hasPendingEdits, "An untouched alias does not block installing an update")
        expect(PanelController.quitAction(session, fromMenu: false) == .proceed, "Untouched names allow normal termination")
        state.beginRename(b)
        guard let draft = state.networkNameDraft else { preconditionFailure("Missing network editor") }
        expect(draft.id == b && draft.name == "Library", "An untouched editor can switch records")
        draft.name = "Library west"
        expect(!session.readyToInstall && session.hasPendingEdits, "A changed alias blocks installing an update")
        state.beginRename(b)
        state.selectedNetwork = a
        state.beginRename(a)
        expect(state.networkNameDraft === draft && draft.name == "Library west" && state.hasNetworkNameChanges,
               "Repeating rename or requesting another record preserves the current draft")
        state.tab = .probe
        state.selectedNetwork = a
        model.forgetNetwork(id: a)
        expect(state.selectedNetwork == nil && state.networkNameDraft === draft && state.hasNetworkNameChanges,
               "Forgetting an unrelated selection preserves the hidden editor")
        expect(PanelController.quitAction(session, fromMenu: false) == .unsaved &&
               PanelController.quitAction(session, fromMenu: true) == .unsaved, "Hidden network edits need confirmation on either quit path")
        state.tab = .account
        state.finishRename(draft, save: false)
        expect(state.renaming == nil && !state.hasNetworkNameChanges && model.rememberedNetworkDisplayName(for: b) == "Library",
               "Cancel discards only the draft")
        state.beginRename(b)
        guard let next = state.networkNameDraft else { preconditionFailure("Missing second editor") }
        next.name = " "
        state.finishRename(next, save: true)
        state.finishRename(draft, save: true)
        state.finishRename(draft, save: false)
        expect(state.networkNameDraft === next && next.name == " " && model.rememberedNetworkDisplayName(for: b) == "Library",
               "An invalid save and stale callbacks cannot finish or overwrite a newer edit")
        next.name = "Archive"
        state.selectedNetwork = c
        state.finishRename(next, save: true)
        expect(state.renaming == nil && !state.hasNetworkNameChanges && model.rememberedNetworkDisplayName(for: b) == "Archive"
            && model.networkLabels.entries[c] == nil, "Save uses the editing record, independent of selection")
        state.beginRename(b)
        state.networkNameDraft?.name = "new"
        state.selectedNetwork = c
        state.tab = .general
        model.forgetNetwork(id: b)
        expect(state.selectedNetwork == c && state.renaming == nil && !state.hasNetworkNameChanges,
               "Deleting the target keeps another selection and clears only the obsolete editor")
        state.beginRename(b)
        expect(state.renaming == nil, "A stale menu action cannot recreate a deleted record")
        state.beginRename(c)
        state.networkNameDraft?.name = "new"
        model.forgetAllNetworks()
        expect(model.rememberedNetworks.isEmpty && state.selectedNetwork == nil && state.renaming == nil && !state.hasNetworkNameChanges,
               "Forget all releases the rename guard even when the network list is not mounted")
    }

    /// Exercise the presentation bindings without activating a status item or a real window.
    private static func browsePanel(_ session: PanelSession) {
        session.dismiss()
        for tab in PreferencePane.allCases { session.preferences.tab = tab }
        session.appear()
        session.switchSection(.history, toggle: false)
        for option in session.history.filterOptions {
            option.perform()
            session.history.search(true)
            session.history.query = "fixture"
            _ = session.rows(for: session.refreshedTimeline())
            expect(session.escape() && session.lower == .history, "Escape leaves search before leaving history")
        }
        session.detached = true
        for station in PanelStation.allCases {
            session.show(station)
            _ = session.reading
            expect(session.showsHistory(width: 680), "Details can be inspected alongside history")
        }
        expect(session.escape(width: 680) && session.lower == nil, "Returning from details closes only the section")
        session.detached = false
    }

    private static func checkPassiveNavigation() async {
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
        model.setMonitoringMode(.recover)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "known"))
        model.authorizeCurrentNetwork()
        await settle { !model.networkDecisionPending }
        let session = PanelSession(model)
        session.appear(refresh: false)
        await service.serve(online, pause: true)
        let round = Task { await model.runAutomaticCycle() }
        await settle { await service.waiting }
        let revision = model.networkRevision
        browsePanel(session)
        expect(model.runningAutomaticOperation && session.reading.isActive && model.currentNetworkAuthorized,
               "Reopening and browsing preserve the original automatic probe and its trust")
        await service.release()
        await round.value
        let completed = await service.requests
        expect(model.isOnline && completed.probes == 1 && completed.logins == 0,
               "The original probe completes once without authenticating")
        let checked = model.lastCheckedAt
        browsePanel(session)
        expect(!model.busy && model.networkRevision == revision && model.lastCheckedAt == checked
               && model.currentNetworkAuthorized && model.automaticLoginEnabled,
               "Reviewing a fresh result leaves the connection and recovery policy intact")
        expect(await service.requests == completed, "Browsing adds no probe, campus discovery or login")
    }

    private static func checkSearchNavigation() async {
        var elapsed: TimeInterval = 0
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true, monotonicNow: { elapsed })
        model.receivePath(usable: false, interfaces: "", linkActive: false)
        let session = PanelSession(model)
        session.appear(refresh: false)
        let wifi = model.wifiRecovery
        let network = WiFiRecoveryNetwork(id: "selected", ssid: "Example", displayName: "Example",
                                          validThrough: Date.distantFuture.timeIntervalSince1970)
        wifi.applyPermissionStatus(.authorized)
        wifi.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [network])
        wifi.setNetworkSelected(network.id, selected: true)
        let before = session.reading
        expect(before.offers(.find), "The disconnected fixture offers one manual search")
        session.perform(.find, from: before, revision: model.networkRevision)
        let searching = session.reading
        expect(searching.offers(.cancel), "The manual search owns the stop action")
        browsePanel(session)
        session.perform(.find, from: before, revision: model.networkRevision)
        session.perform(.cancel, from: searching, revision: model.networkRevision &+ 1)
        expect(wifi.status == .searching && !wifi.autoJoinEnabled, "Navigation and obsolete actions leave the search running")
        await settle { wifi.status != .searching }
        wifi.setAutoJoinEnabled(true)
        await wifi.refreshOnce()
        let waiting = wifi.diagnosticSummary
        expect(wifi.status == .waiting && waiting.contains("attempts=2 ") && waiting.contains("retrySeconds=2 "),
               "The preview radio completed one manual and one automatic attempt")
        browsePanel(session)
        expect(wifi.diagnosticSummary == waiting && wifi.selectedNetworkIDs == [network.id],
               "Viewing history and settings preserves the radio target and retry deadline")
        elapsed += 1
        await wifi.refreshOnce()
        expect(wifi.diagnosticSummary.contains("attempts=2 "), "A passive switch cannot bring the retry forward")
        elapsed += 1
        await wifi.refreshOnce()
        expect(wifi.diagnosticSummary.contains("attempts=3 ") && wifi.diagnosticSummary.contains("retrySeconds=5 "),
               "The original retry deadline and backoff sequence remain in force")
        expect(await service.requests == (0, 0, 0), "Browsing a disconnected network sends no Internet or login requests")
    }

    private static func checkRequestOwnership() async {
        for path in ["automatic", "manual", "system"] {
            let service = PanelFixture()
            await service.serve(online, pause: true)
            let model = AppModel(client: service, isolated: true, systemConnectivityProbe: { _ in
                if path == "system" { return await service.probe() }
                return await service.result
            })
            if path == "automatic" { model.setMonitoringMode(.observe) }
            model.receivePath(usable: path != "system", interfaces: "fixture",
                identity: NetworkIdentity(fingerprint: "test"), physicalConnected: true)
            let session = PanelSession(model)
            session.visible = true
            let job = Task {
                if path == "automatic" { await model.runAutomaticCycle() }
                else if path == "system" { model.refreshSystemConnectivity() }
                else { model.checkConnection() }
            }
            await settle { await service.waiting }
            let active = session.reading
            expect(active.isActive, "The in-flight check has an explicit stop action")
            let next = model.nextCheckAt
            for full in [false, true] {
                session.check(full: full)
                expect(session.reading.isActive && model.nextCheckAt == next,
                       "A check command must not cancel an in-flight " + path + " probe")
            }
            session.stopDisplayedCheck(revision: model.networkRevision &+ 1)
            expect(session.reading.isActive, "A stale stop command cannot affect the current connection")
            if active.actions.isEmpty {
                session.stopDisplayedCheck(revision: model.networkRevision)
            } else {
                session.perform(.cancel, from: active, revision: model.networkRevision)
            }
            expect(!model.busy && !model.systemPathIsChecking, "Explicit stop still cancels " + path)
            await service.release()
            await job.value
            expect(model.lastInternetCheck == nil && (path != "system" || model.systemConnectivity == nil), "A stopped check cannot publish a late result")
        }
    }

    private static func checkAutomaticReceipt() async {
        for recovered in [true, false] {
            let service = PanelFixture()
            await service.serve(portal)
            await service.verifyAfterLogin(recovered ? online : portal)
            let model = AppModel(client: service, isolated: true,
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"), verificationSleep: { _ in })
            model.setMonitoringMode(.recover)
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "known"))
            model.authorizeCurrentNetwork()
            await settle { !model.networkDecisionPending }
            let session = PanelSession(model)
            await model.runAutomaticCycle()
            expect(session.receipt == nil, "One failed check is not a recovery")
            let task = Task { await model.runAutomaticCycle() }
            await settle { await service.waiting }
            expect(session.receipt == nil, "Portal acceptance alone cannot confirm Internet recovery")
            await service.release()
            await task.value
            expect(await service.logins == 1, "One simulated submission before verification")
            expect(recovered ? session.receipt?.count == 1 : session.receipt == nil, "Only verified recovery earns a receipt")
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "changed"))
            expect(session.receipt == nil, "A new path does not inherit a recovery notice")
        }
    }

    private static func checkPartialReceipts() async {
        for peer in [ConnectivityEndpointState.notCompleted, .redirect, .timeout] {
            let service = PanelFixture()
            await service.serve(portal)
            await service.verifyAfterLogin(.init(appleResult: .init(state: .success, elapsed: 0.01),
                microsoftResult: .init(state: peer, elapsed: 0.02), mode: .quick))
            let model = AppModel(client: service, isolated: true,
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"), verificationSleep: { _ in })
            model.setMonitoringMode(.recover)
            model.setProbeMode(.quick)
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "known"))
            model.authorizeCurrentNetwork()
            await settle { !model.networkDecisionPending }
            let session = PanelSession(model)
            await model.runAutomaticCycle()
            let task = Task { await model.runAutomaticCycle() }
            await settle { await service.waiting }
            await service.release()
            await task.value
            expect(peer == .notCompleted ? session.receipt?.count == 1 : session.receipt == nil,
                   "Quick verification distinguishes an unobserved peer from a failed peer: \(peer)")
        }
        let partial = ConnectivityReport(appleResult: .init(state: .success, elapsed: 0.01),
            microsoftResult: .init(state: .redirect, elapsed: 0.02, campusAreaHint: .teaching,
                                   authenticationRequired: true), mode: .complete)
        for path in ["offline", "partial", "verified", "cancel", "handoff", "visible", "reclosed"] {
            let service = PanelFixture()
            await service.serve(portal)
            await service.verifyAfterLogin(partial)
            let model = AppModel(client: service, isolated: true,
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"), verificationSleep: { _ in })
            model.setMonitoringMode(.recover)
            model.setProbeMode(.complete)
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "known"))
            model.authorizeCurrentNetwork()
            await settle { !model.networkDecisionPending }
            let session = PanelSession(model)
            await model.runAutomaticCycle()
            let task = Task { await model.runAutomaticCycle() }
            await settle { await service.waiting }
            await service.serve(path == "offline" ? portal : path == "partial" ? partial : online, pause: true)
            await service.release()
            await settle { await service.waiting }
            expect(session.receipt == nil, "A partial first verification must not announce recovery: \(path)")
            switch path {
            case "cancel": model.cancelCurrentOperation()
            case "handoff": model.receivePath(usable: true, interfaces: "new", identity: NetworkIdentity(fingerprint: "new"))
            case "visible": session.appear(refresh: false)
            case "reclosed": session.appear(refresh: false); session.dismiss()
            default: break
            }
            await service.release()
            await task.value
            expect(await service.logins == 1, "Verification never resubmits: \(path)")
            expect(path == "verified" ? session.receipt?.count == 1 : session.receipt == nil,
                   "Only a resolved background verification counts: \(path)")
            session.dismiss()
            await service.serve(online)
            await model.runAutomaticCycle()
            expect(path == "verified" ? session.receipt?.count == 1 : session.receipt == nil,
                   "An independent healthy check cannot complete a past login: \(path)")
        }
    }

    private static func checkDismissedNetwork() async {
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
        model.area = .dormitory
        model.setMonitoringMode(.recover)
        let session = PanelSession(model)
        session.appear(refresh: false)
        await service.serve(portal)
        var previous: LinkPresentation?
        for (key, prompt) in [("first", true), ("second", true), ("first", false)] {
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: key), linkActive: true,
                              sessionOnlyTrust: true)
            await model.runAutomaticCycle()
            expect(session.reading.offers(.deny) == prompt, "Dismissal is specific to one path, even with a shared label")
            if prompt {
                let current = session.reading
                if let previous {
                    expect(previous.question?.title == current.question?.title && previous.attachment != current.attachment
                           && previous.offers(.once) && current.offers(.once), "Identical prompts belong to distinct attachments")
                    // A delayed callback may read the new revision while still carrying the old question.
                    session.perform(.once, from: previous, revision: model.networkRevision)
                    expect(!model.networkDecisionPending && !model.currentNetworkAuthorized,
                           "An old prompt cannot grant temporary trust on the new attachment")
                    session.perform(.deny, from: previous, revision: model.networkRevision)
                    expect(session.reading.offers(.deny), "An old dismissal cannot hide the new question")
                }
                previous = current
                session.perform(.deny, from: session.reading, revision: model.networkRevision)
                expect(!session.reading.offers(.deny), "Dismissed a single question")
            }
        }
        expect(await service.logins == 0, "No submission on unknown networks")
    }

    private static func checkWithoutLogin() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let file = root.appendingPathComponent("network-memory.json")
        let descriptor = NetworkDescriptor(kind: "ethernet", raw: [
            "gw": "02:00:00:00:ab:01", "gwip": "192.0.2.1", "net": "192.0.2.0/24"
        ])
        var memory = NetworkMemory(salt: "00112233445566778899aabbccddeeff")
        _ = memory.remember(descriptor, area: "teaching", proofTeaching: true, proofDormitory: false,
                            now: Date(), newID: "0011223344556677")
        try NetworkMemoryFile.write(memory.encoded(), to: file)
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"), memoryStore: file)
        model.setMonitoringMode(.recover)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "known"),
                          linkActive: true, descriptors: [descriptor])
        let session = PanelSession(model)
        expect(model.networkRemembered, "A known attachment can be checked without submitting")
        await service.pauseDiscovery()
        session.check(full: true)
        await settle { await service.waiting }
        let reading = session.reading
        expect(reading.title == SharedCopy.t("workspace.panel.online") && reading.isActive,
               "Independent confirmation keeps the measured online status")
        expect(reading.subtitle == SharedCopy.t("workspace.panel.verify") && reading.position == .connected,
               "Discovery after a successful check does not announce login")
        await service.release()
        await settle { !model.busy }
        expect(!model.confirmingServiceAfterProbe && !session.reading.isActive, "Service check completes")
        expect(await service.logins == 0, "No credentials during asynchronous service confirmation")
        let time = model.campusServiceCheckedAt!
        let prefix = PanelTime.clock(time) + " "
        expect(PanelDetails.serviceText(model) == prefix + "已确认", "Details timestamp the current service observation")
        expect(PanelDetails.loginText(model.lastLoginObservation, now: time) == "无记录", "Verification is not a login")
        expect(PanelDetails.loginText(.notSubmitted(time), now: time) == prefix + "未提交", "Unsent attempt")
        expect(PanelDetails.loginText(.finished(time, .uncertain), now: time) == prefix + "结果未知", "Uncertain attempt")
        expect(PanelDetails.loginText(.finished(time, .success), now: time) == prefix + "成功", "Accepted attempt")
        expect(PanelDetails.loginText(.finished(time, .rejected), now: time) == prefix + "被拒绝", "Rejected attempt")

        await service.serve(portal)
        await model.runAutomaticCycle()
        expect(!session.reading.isActive && session.reading.lift == 0, "Waiting between probes is not a login")
        await service.serve(online, pause: true)
        let checking = Task { await model.runAutomaticCycle() }
        await settle { await service.waiting }
        let retry = session.reading
        await service.release()
        await checking.value
        expect(retry.position == .campus && retry.isActive && retry.lift == 0.06, "Actual second portal probe begins recovery")
        expect(await service.logins == 0 && session.reading.position == .connected, "Probe recovery needs no submission")
        session.visible = true
        model.authorizeCurrentNetwork()
        await settle { !model.networkDecisionPending }
        guard let trust = model.sessionTrust, trust.remembered, let withdraw = session.revokeApproval(trust) else {
            fatalError("A remembered attachment can independently have a temporary grant")
        }
        let saved = try Data(contentsOf: file)
        await service.serve(online, pause: true)
        let pending = Task { await model.runAutomaticCycle() }
        await settle { await service.waiting }
        withdraw()
        expect(model.currentNetworkAuthorized && session.revokeApproval(trust) == nil,
               "An active check cannot be cancelled by a stale confirmation")
        await service.release()
        await pending.value
        session.revokeApproval(trust)?()
        let unchanged = try Data(contentsOf: file) == saved
        expect(!model.currentNetworkAuthorized && model.networkRemembered && unchanged,
               "Withdrawing session trust preserves the remembered network")
        expect(model.automaticLoginEnabled && model.hasSavedCredentials && model.isOnline,
               "Withdrawal leaves the mode, account and live connection intact")
        expect(await service.logins == 0, "Trust management does not submit credentials")
    }

    private static func checkWebsiteLoginOffers() async {
        struct Site: WebsiteChecking {
            let reply: WebsiteProbeResult
            func probe(_ input: String, strategy: WebsiteProbeStrategy) async -> WebsiteProbeResult { reply }
        }
        let url = URL(string: "https://fixture.invalid/")!
        let target = WebsiteTarget(url: url.absoluteString)
        let cases: [(WebsiteProbeResult, Bool, Bool)] = [
            (.failure(.timedOut, url: url, strategy: .system, elapsed: 1), true, false),
            (.response(403, url: url, strategy: .system, elapsed: 0.1), true, true),
            (.response(302, url: url, strategy: .system, elapsed: 0.1, location: "https://net.szu.edu.cn/srun_portal_pc"), false, false),
            (.response(200, url: url, strategy: .system, elapsed: 0.1), false, true)
        ]
        for (reply, menu, force) in cases {
            let service = PanelFixture()
            var offset: TimeInterval = 0
            let model = AppModel(client: service, isolated: true, now: { Date().addingTimeInterval(offset) },
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"),
                websiteChecker: Site(reply: reply), initialWebsiteTargets: [target])
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "site"))
            model.setProbeMode(.complete)
            model.checkConnection()
            await settle { !model.busy }
            expect(!LinkPresentation.read(model).actions.contains(.force), "A check alone never promotes forced login")
            let previous = PanelLoginOffer(model)
            if force {
                model.connect()
                await settle { !model.busy }
                expect(model.offerForcedLogin && previous != PanelLoginOffer(model), "An explicit request creates a new offer")
            }
            let reading = LinkPresentation.read(model)
            let login = PanelLoginOffer(model)
            expect(login?.inMenu == menu && login?.force == force, "Preserve the service's manual option and distinguish preflight")
            expect(reading.position == .connected && reading.actions.contains(.force) == (force && !menu),
                   "Only an explicit request with passing tests can promote forced login")
            if menu { expect(reading.subtitle.contains(target.displayName), "Keep the failing website visible") }
            offset = ConnectivityPresentation.lifetime
            expect(PanelLoginOffer(model) == nil, "An expired result cannot offer login")
            expect(await service.logins == 0, "Inspecting offers never submits credentials")
        }
    }

    private static func checkMenuAndMotion() {
        let state = HistorySelection()
        let options = state.filterOptions
        let menu = PanelChoiceMenu(options)
        expect(menu.items.map(\.title) == PanelFilter.allCases.map(\.title), "Only actionable history filters")
        expect(menu.items.filter { $0.state == .on }.count == 1 && menu.items.allSatisfy(\.isEnabled), "One active filter")
        state.select(UUID())
        options[menu.items[1].tag].perform()
        expect(state.filter == .samples && state.selected == nil, "Selection belongs to its filter")
        let id = UUID()
        state.select(id)
        state.filterOptions[1].perform()
        expect(state.selected == id, "Reselecting a filter preserves its expanded row")

        let base = NSRect(x: 100, y: 200, width: 300, height: 141)
        let pull = PanelPull(origin: NSPoint(x: 32, y: 50), frame: base)
        let threshold = DashboardLayout.detachDistance
        let before = pull.update(NSPoint(x: 32, y: 51 - threshold), detached: false)
        let after = pull.update(NSPoint(x: 32, y: 50 - threshold), detached: false)
        expect(!before.detach && after.detach, "Title bar only at the drag threshold")
        expect(abs(before.frame.minY - after.frame.minY) <= 2, "The pointer keeps its anchor when the title bar appears")
        expect(after.frame.height == base.height + DashboardLayout.titlebarInset, "Only the title bar adds height")
        let back = pull.update(pull.origin, detached: true)
        expect(back.detach && back.frame.origin == base.origin, "Reversing a drag does not reattach")
        expect(PanelWave.index(at: 0) == 0 && PanelWave.index(at: 0.35) == PanelWave.halfCycle
            && PanelWave.index(at: 0.7) == 0, "A complete status item wave")
        let shapes = (0...PanelWave.halfCycle).map(PanelWave.shape)
        let peak = shapes[0], middle = shapes[PanelWave.halfCycle / 2]
        let interrupted = peak.settling(0.07)
        expect(peak.starting(from: interrupted, elapsed: 0) == interrupted &&
               peak.starting(from: .resting, elapsed: PanelWave.riseDuration) == peak,
               "The menu wave joins its cycle from the last visible shape")
        checkStringMotion()
        checkLinkGeometry(expect)
        checkMenuLanding(expect)
        checkTransitionPaths()
        expect(peak.amplitude == 2.6 && shapes.last?.amplitude == -2.6, "Wave flips vertically around the dot")
        expect(middle.amplitude == 0 && middle.thickness > 0 && middle.thickness < peak.thickness,
               "A wave never loses the trace while crossing its centre")
        expect(peak.settling(0) == peak && peak.settling(0.18) == .resting
            && (0...2.59).contains(peak.settling(0.1).amplitude), "A successful check eases out from the last rendered frame")
        for symbol: LinkPresentation.Symbol in [.connected, .disconnected, .cut, .active, .unknown] {
            let image = PanelController.icon(symbol)
            expect(image.isTemplate && image.size == NSSize(width: 22, height: 16), "Constant menu item geometry")
        }
        expect(URL(string: SharedLinks.projectURL)?.absoluteString == "https://github.com/zhihebai/SZUConnect"
            && SharedCopy.t("workspace.panel.author").contains("zhihebai"), "Project link and attribution")
        let curve = (0...120).map { PanelCurve.move.value(Double($0) / 120) }
        expect(curve.first == 0 && curve.last == 1 && curve == curve.sorted(), "Window motion never overshoots")

        typealias Pose = StatusPanelFlight.Pose
        func levels(_ pose: Pose) -> [CGFloat] {
            [pose.extent, pose.opacity, pose.travel, 1 - pose.menuInk, pose.content, pose.textOpacity]
        }
        expect(levels(.closed).allSatisfy { $0 == 0 } && levels(.open).allSatisfy { $0 == 1 },
               "Opening replaces the travelling mark with the full panel")
        let wide = CGSize(width: DashboardLayout.expandedWidth, height: 480)
        for opening in [true, false] {
            let start: Pose = opening ? .closed : .open
            let end: Pose = opening ? .open : .closed
            let path = StatusPanelFlight(opening: opening, from: start)
            let partial = path.sample(path.duration / 4)
            let reverse = StatusPanelFlight(opening: !opening, from: partial)
            expect(path.sample(0) == start && path.sample(path.duration) == end, "The panel reaches both endpoints")
            let resumed = reverse.sample(reverse.duration * 1e-8)
            expect(reverse.sample(0) == partial && reverse.sample(reverse.duration) == start &&
                   zip(levels(partial), levels(resumed)).allSatisfy { abs($0 - $1) < 1e-5 },
                   "Reversing preserves the last drawn panel, mark and text")
            for segment in [path, reverse] {
                let frames = (0...32).map { levels(segment.sample(segment.duration * Double($0) / 32)) }
                expect(zip(frames, frames.dropFirst()).allSatisfy { before, after in
                    zip(before, after).allSatisfy { a, b in (0...1).contains(b) && (segment.opening ? a <= b : a >= b) }
                }, "Every channel stays in range and moves only toward its target")
            }
            for (size, flipped) in [(DashboardLayout.minimumWindowSize, true), (wide, false)] {
                let pivot = CGPoint(x: size.width / 3, y: size.height / 2)
                let bounds = CGRect(x: -pivot.x, y: -pivot.y, width: size.width, height: size.height)
                for x in [6, size.width - 6] {
                    let transform = partial.transform(size: size, pivot: pivot, fromLeft: x, flipped: flipped)
                    let anchor = CGPoint(x: x - pivot.x, y: flipped ? bounds.minY : bounds.maxY)
                    let fixed = anchor.applying(transform)
                    expect(abs(fixed.x - anchor.x) < 1e-6 && abs(fixed.y - anchor.y) < 1e-6,
                           "The top anchor stays fixed at either screen edge")
                    expect(transform.a > 0 && transform.a < 1 && transform.a == transform.d &&
                           bounds.insetBy(dx: -1e-6, dy: -1e-6).contains(bounds.applying(transform)) &&
                           Pose.open.transform(size: size, pivot: pivot, fromLeft: x, flipped: flipped).isIdentity,
                           "The panel scales uniformly within its final bounds and opens at full size")
                }
            }
        }

        let resize = (0...120).map { PanelCurve.resize.value(Double($0) / 120) }
        expect(resize.first == 0 && resize.last == 1 && resize == resize.sorted(), "Resize reaches its target without overshoot")
        expect(PanelWindowMotion.panelDuration == 0.34 && PanelWindowMotion.paneDuration == 0.28,
               "The expanding panel and preference pane have distinct timing")
        for duration in [PanelWindowMotion.panelDuration, PanelWindowMotion.paneDuration] {
            let at100 = PanelCurve.resize.value(0.1 / duration)
            expect((0.28...0.62).contains(at100), "A visible portion of the resize remains after the first 100 ms")
            expect(PanelCurve.resize.value(0.24 / duration) > 0.88, "The final frames ease into place")
        }

        var motion = LinkMotion()
        var input = LineInput(position: .connected, tone: .normal, lift: 1, busy: false, width: 300)
        motion.aim(input)
        expect(!motion.live, "No frame updates while idle")
        var sample = LinkMotion()
        var probe = input
        sample.aim(probe)
        probe.busy = true
        sample.aim(probe)
        sample.step(1.0 / 60)
        let started = sample.sweep.value
        expect(started > 0 && started < 1 && sample.pulses.isEmpty, "A sweep builds without a success pulse")
        probe.busy = false
        sample.aim(probe)
        expect(sample.sweep.value == started && sample.pulses.isEmpty, "Cancellation preserves continuity")
        for _ in 0..<90 { sample.step(1.0 / 60) }
        expect(!sample.live && sample.sweep.value == 0, "No residual animation after cancellation")
        probe.resultTime = Date(timeIntervalSinceReferenceDate: 100)
        sample.aim(probe)
        probe.cursor = 36
        sample.aim(probe)
        expect(sample.pulses.map(\.strength) == [3], "Pulse once per fresh connected result, not per view update")
        probe.position = .campus
        probe.lift = 0
        sample.aim(probe)
        for _ in 0..<6 { sample.step(1.0 / 60) }
        let previousLift = sample.lift.value
        probe.position = .connected
        probe.lift = 1
        probe.resultTime = Date(timeIntervalSinceReferenceDate: 101)
        sample.aim(probe)
        expect(sample.pulses.map(\.strength) == [3, 9] && sample.lift.value == previousLift,
               "Recovery keeps its velocity and replaces the light pulse with a single strong one")
        for _ in 0..<195 { sample.step(1.0 / 120) }
        expect(!sample.live && sample.lift.value == 1, "A restored connection settles at 120 Hz")
        expect(LineInput.drag(40) == 17 && LineInput.drag(-40) == -17 && LineInput.hover(48) == 0, "Bounded pointer input")
        input.pull = LineInput.drag(18)
        motion.aim(input)
        motion.step(1.0 / 60)
        expect(abs(motion.hover.value - 1.34465625) < 0.0001, "Two substeps at 60 Hz")
        input.pull = 0
        input.release = 1
        input.busy = true
        motion.aim(input)
        motion.aim(input)
        expect(motion.pulses.count == 1 && motion.busy, "Release and check share a single pulse")
        input.position = .disconnected
        input.lift = 0
        input.busy = false
        input.tone = .warning
        motion.aim(input)
        motion.step(1.0 / 60)
        expect(motion.lift.value > 0.95 && motion.lift.value < 1, "Losing the link bends it from its current height")
        input.gaps = [LinkGap(id: id, first: 0.2, last: 0.27)]
        motion.aim(input)
        for _ in 0..<240 { motion.step(1.0 / 120) }
        expect(!motion.live && motion.gaps.first?.id == id && motion.past.value == 1, "A static timeline settles")
        input.gaps = nil
        input.busy = true
        motion.aim(input)
        expect(motion.live, "An active check requests frames")
        input.reduce = true
        motion.aim(input)
        expect(!motion.live && motion.pulses.isEmpty && motion.gaps.isEmpty, "Reduced motion paints the final state")
        input.reduce = false
        input.visible = false
        motion.aim(input)
        let elapsed = motion.elapsed
        motion.step(0.2)
        expect(!motion.live && motion.elapsed == elapsed, "A hidden window doesn't simulate frames")
    }

    private static func checkTransitionPaths() {
        let online = LineInput(position: .connected, tone: .normal, lift: 1, busy: false, width: 300)
        for hz in [60, 120] {
            let dt = 1.0 / Double(hz)
            var trace = LinkMotion()
            var next = online
            next.position = .disconnected
            next.tone = .warning
            next.lift = 0
            trace.aim(next)
            trace.reveal()
            expect(trace.lift.value == 1 && trace.live, "An unplugged line falls on first appearance")
            for _ in 0..<hz*2 { trace.step(dt) }
            expect(trace.reach.value == 66 && trace.bend.value == 4 && !trace.live, "Short disconnected tip")
            next.position = .network
            next.lift = 0.5
            next.attachment = 1
            trace.aim(next)
            expect(trace.reach.value == 66 && trace.bend.value == 4, "Attaching keeps the previous end in place")
            for _ in 0..<hz/10 { trace.step(dt) }
            expect((66..<150).contains(trace.reach.value) && trace.lift.value > 0, "Cable unrolls while rising")
            next.position = .uncertain
            next.lift = 0
            trace.aim(next)
            for _ in 0..<hz*2 { trace.step(dt) }
            expect(trace.sag.value == 1 && trace.middle.value == 0 && !trace.live, "Unknown cause has no solid campus marker")
            next.position = .campus
            for target: CGFloat in [0.06, 0.34, 0.64, 0.9, 0.82, 0.5, 0] {
                next.lift = target
                let previous = trace.lift.value
                trace.aim(next)
                expect(trace.lift.value == previous && trace.lift.target == target, "Changing stage preserves position")
                for _ in 0..<hz*2 { trace.step(dt) }
                expect(trace.lift.value == target && trace.bend.value == 150 && trace.middle.value == 1 &&
                    trace.sag.value == 0 && !trace.live, "A held or failed stage settles at its measured height")
            }
            next = online
            trace.aim(next)
            for _ in 0..<hz*2 { trace.step(dt) }
            next.busy = true
            next.probing = true
            trace.aim(next)
            trace.aim(next)
            expect(trace.pulses.map(\.strength) == [6], "A visible probe plucks once")
            next = online
            next.attachment = 2
            trace.aim(next)
            expect(trace.pulses.map(\.strength) == [9], "Handoff removes the previous network's wave")
            next.gaps = [LinkGap(id: UUID(), first: 0.2, last: 0.3)]
            trace.aim(next)
            trace.settle()
            trace.reveal()
            expect(trace.past.value == 0 && trace.live, "Opening directly into history expands its gaps")
            next.reduce = true
            trace.aim(next)
            trace.reveal()
            expect(!trace.live && trace.past.value == 1, "Reduced motion skips the reveal")
        }
    }

    private static func checkStringMotion() {
        let online = LineInput(position: .connected, tone: .normal, lift: 1, busy: false, width: 300)
        let offline = LineInput(position: .campus, tone: .warning, lift: 0, busy: false, width: 300)
        expect(LineInput.press(0) > 0 && LineInput.press(12) == LineInput.drag(12),
               "A stationary press bends the string and longer drags take over")
        for hz in [60, 120] {
            let dt = 1.0 / Double(hz)
            var link = LinkMotion()
            link.aim(offline)
            link.aim(online)
            for _ in 0..<(hz / 8) { link.step(dt) }
            expect(link.pulses.first?.waiting == true && link.pulses.first?.amplitude == 0,
                   "The incoming tip cannot vibrate before contact")
            var reversed = link
            reversed.aim(offline)
            expect(reversed.pulses.isEmpty, "Lost connection cancels pending impact")
            var timeline = link
            var past = online
            past.gaps = []
            timeline.aim(past)
            expect(timeline.pulses.isEmpty, "History cancels a pending impact")
            var peak: CGFloat = 0
            for _ in 0..<hz {
                link.step(dt)
                peak = max(peak, link.pulses.first?.amplitude ?? 0)
            }
            expect(peak > 8 && peak <= 9, "Full recovery wave after the tip arrives")
            for _ in 0..<hz { link.step(dt) }
            expect(!link.live && link.pulses.isEmpty, "The clock stops after recovery")
            for pull: CGFloat in [-17, 17] {
                var quick = LinkMotion()
                quick.aim(online)
                var released = online
                released.release = 1
                released.releasedPull = pull
                quick.aim(released)
                expect(quick.pulses.first?.amplitude == 0, "No impulse discontinuity on the first frame")
                for _ in 0..<(hz / 20) { quick.step(dt) }
                let amplitude = quick.pulses.first?.amplitude ?? 0
                expect(abs(amplitude) > 10 && amplitude * pull < 0, "Fast drags preserve distance and recoil direction")
                for n in 2...12 {
                    released.release = UInt(n)
                    quick.aim(released)
                }
                expect(quick.pulses.count == 4, "Repeated flicks stay bounded")
                released.reduce = true
                quick.aim(released)
                expect(!quick.live && quick.pulses.isEmpty, "Reduce Motion clears stored tension immediately")
            }
        }
    }

    private actor FeedGate {
        var calls = 0
        var waiting: CheckedContinuation<Data, Never>?
        func fetch() async -> Data {
            calls += 1
            return await withCheckedContinuation { waiting = $0 }
        }
        func finish(_ value: Data) { waiting?.resume(returning: value); waiting = nil }
    }

    private static func checkReleaseFallback() async throws {
        let version = MacVersion("1.2.0")!
        let name = "SZUConnect-1.2.0-macOS-universal.dmg"
        let digest = String(repeating: "af", count: 32)
        let line = digest + "  " + name
        let parsed = try MacReleaseClient.checksum(Data(("other  file\r\n" + line + "\r\n").utf8), name: name)
        expect(parsed == digest, "Read only the exact universal DMG checksum")
        for input in [line + "\n" + line, line + ".zip", "x" + line.dropFirst(), line.replacingOccurrences(of: "  ", with: "  ../"),
                      String(repeating: "\n", count: 65536) + line, ""] {
            do {
                _ = try MacReleaseClient.checksum(Data(input.utf8), name: name)
                preconditionFailure("Invalid digest list")
            } catch UpdateFailure.unavailable { expect(true, "Reject ambiguous or malformed checksums") }
        }
        func response(_ code: Int, _ fields: [String: String]) -> HTTPURLResponse {
            HTTPURLResponse(url: MacRelease.feed, statusCode: code, httpVersion: nil, headerFields: fields)!
        }
        let tag = SharedLinks.projectURL + "/releases/tag/v"
        let stable = try MacReleaseClient.stableVersion(response(302, ["Location": tag + "1.2.0"]))
        expect(stable == version, "Latest stable tag")
        for url in [tag + "1.2.0?x", tag + "1.2.0-beta", tag + "../1.2.0", tag.lowercased() + "1.2.0",
                    "https://example.org/releases/tag/v1.2.0", ""] {
            do {
                _ = try MacReleaseClient.stableVersion(response(302, ["Location": url]))
                preconditionFailure("Unexpected release location")
            } catch UpdateFailure.unavailable { expect(true, "Only accept canonical tags from this repository") }
        }
        let time = Date(timeIntervalSince1970: 100)
        let rate = MacReleaseClient.RateLimit(response(403, ["X-RateLimit-Remaining":"0", "X-RateLimit-Reset":"700"]), now: time)!
        expect(rate.delay == 601, "Honor reset time")
        expect(MacReleaseClient.RateLimit(response(429, ["Retry-After":"23"]))?.delay == 24, "Honor retry-after")
        expect(MacReleaseClient.RateLimit(response(403, [:])) == nil, "Do not mask other denials")
        expect(MacReleaseClient.RateLimit(response(200, ["X-RateLimit-Remaining":"0"])) == nil, "Use last valid response")
        actor Counter {
            var requests = 0
            func count() { requests += 1 }
        }
        let count = Counter()
        let client = MacReleaseClient(readFeed: {
            await count.count()
            throw rate
        }, fallback: { _ in nil })
        for _ in 0..<2 { _ = try await client.newest(after: version) }
        expect(await count.requests == 1, "Repeated checks respect the API cooldown")
        let cancelled = Task {
            withUnsafeCurrentTask { $0?.cancel() }
            return try await client.newest(after: version)
        }
        do { _ = try await cancelled.value; preconditionFailure("Cancelled check") }
        catch is CancellationError { expect(true, "Cancelled checks cannot launch fallback requests") }

        var delay: Duration?
        for seconds in [60, 120, 240, 480, 900, 900] {
            delay = ApplicationUpdates.nextRetry(after: delay)
            expect(delay == .seconds(seconds), "Retry progressively up to the normal interval")
        }
        let test = PanelNotifications.updateRequest(version: nil)
        let notification = PanelNotifications.updateRequest(version: "1.2.1")
        expect(test.identifier != notification.identifier && test.content.title.contains("测试"), "Separate test notice")
        expect(notification.content.title.contains("1.2.1") && notification.trigger == nil, "Immediate versioned alert")
    }

    private static func checkUpdates() async throws {
        try await checkReleaseFallback()
        let current = MacVersion("1.2.0")!
        for bad in ["1", "01.2.0", "1.-2.0", "1.2.3-beta", "1.2.3.4", "2.0.0/", "+1.2.0"] {
            expect(MacVersion(bad) == nil, "Reject invalid release tag")
        }
        let digest = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        func entry(_ v: String, _ flags: String = "") -> [String: Any] {
            let name = "SZUConnect-\(v)-macOS-universal.dmg"
            let path = SharedLinks.projectURL + "/releases/download/v" + v + "/" + name
            let asset: [String: Any] = [
                "name": name, "state": flags == "busy" ? "open" : "uploaded", "size": 3,
                "browser_download_url": flags == "foreign" ? path + "?extra" : path,
                "digest": flags == "missing" ? "" : "sha256:" + digest
            ]
            return ["tag_name": "v" + v, "draft": flags == "draft", "prerelease": flags == "beta",
                    "assets": flags == "win" ? [] : flags == "duplicate" ? [asset,asset] : [asset]]
        }
        let none = try JSONSerialization.data(withJSONObject: [
            entry("1.2.0"), entry("1.1.0"), entry("3.0.0", "draft"), entry("4.0.0", "beta"), entry("5.0.0", "win")
        ])
        expect(try MacRelease.newest(in: none, after: current) == nil, "Never downgrade or install previews")
        for flags in ["busy", "foreign", "missing", "duplicate"] {
            let bad = try JSONSerialization.data(withJSONObject: [entry("2.0.0", flags)])
            do { _ = try MacRelease.newest(in: bad, after: current); preconditionFailure() }
            catch UpdateFailure.unavailable { expect(true, "Incomplete or redirected packages are ineligible") }
        }
        let list = try JSONSerialization.data(withJSONObject: [
            entry("1.2.1"), entry("1.10.0"), entry("1.9.9"), entry("2.0.0", "win")
        ])
        let item = try MacRelease.newest(in: list, after: current)!
        expect(item.version.text == "1.10.0", "Numeric order and Mac asset availability")
        func withNotes(_ body: Any) throws -> MacRelease {
            var release = entry("1.10.0")
            release["body"] = body
            let data = try JSONSerialization.data(withJSONObject: [release, entry("1.11.0", "win")])
            return try MacRelease.newest(in: data, after: current)!
        }
        let plain = try withNotes("适用于 macOS 14 及以上。\r\n\r\n- 新增分步引导。\r\n* 支持检查和安装更新。")
        expect(plain.changes == ["新增分步引导。", "支持检查和安装更新。"], "Read unsectioned release bullets")
        let scoped = try withNotes("""
            ## 通用
            - 连接更快
            ## Windows
            - 任务栏
            ## macOS
            * 菜单栏
            - 连接更快
            - [网页](https://example.com)
            - https://example.com
            - <script>test</script>
            - 位置\u{202E}不明
            ## 下载
            - 安装说明
            """)
        expect(scoped.changes == ["连接更快", "菜单栏"], "Summarize only plain common and Mac changes")
        expect(scoped.sameInstaller(as: plain) && scoped != plain, "Release text can change independently of the installer")
        for unusable in [NSNull(), 12, "", "## Windows\n- 通知区", "<!--\n- draft\n-->",
                         "```\n- code\n```", "- " + String(repeating: "a", count: 32768)] as [Any] {
            expect(try withNotes(unusable) == item, "Missing or unusable notes do not affect release eligibility")
        }
        let long = String(repeating: "登", count: 101)
        let bounded = try withNotes("- \(long)\n- 2\n- 3\n- 4\n- 5")
        expect(bounded.changes == [String(long.prefix(99)) + "…", "2", "3", "4"], "Bound the in-app summary")
        try item.validate(Data("abc".utf8))
        do { try item.validate(Data("abd".utf8)); preconditionFailure() }
        catch UpdateFailure.invalid { expect(true, "Reject corrupt download") }

        let suite = "test." + UUID().uuidString
        let prefs = UserDefaults(suiteName: suite)!
        defer { prefs.removePersistentDomain(forName: suite) }
        let gate = FeedGate()
        var online = false
        let updates = ApplicationUpdates(defaults: prefs, version: current.text, enabled: { true },
                                         online: { online }, feed: { await gate.fetch() })
        updates.check(quietly: true)
        expect(updates.phase == .idle && updates.automatic, "No background check offline")
        online = true
        updates.checkIfDue()
        updates.checkIfDue()
        await settle { await gate.waiting != nil }
        expect(await gate.calls == 1, "Startup and network recovery share one background request")
        updates.setAutomatic(false)
        await gate.finish(list)
        await Task.yield()
        expect(updates.phase == .idle && updates.release == nil, "Disable invalidates late background completion")
        let next = ApplicationUpdates(defaults: prefs, version: current.text, enabled: { true },
                                      online: { true }, feed: { throw UpdateFailure.connection })
        expect(!next.automatic, "Persist opt out")
        next.check()
        await settle { next.phase == .failed }
        updates.check()
        updates.check()
        await settle { await gate.waiting != nil }
        expect(await gate.calls == 2, "Manual checks coalesce and work when automatic checks are disabled")
        await gate.finish(list)
        await settle { updates.phase == .available }
        expect(updates.release == item, "Expose verified release metadata")
        updates.check()
        await settle { await gate.waiting != nil }
        await gate.finish(none)
        await settle { updates.phase == .latest }
        expect(updates.release == nil, "Withdrawn release clears indicator")
        updates.setAutomatic(true)
        updates.checkIfDue()
        expect(await gate.calls == 3, "No repeated polling immediately after a manual check")
        var reminders = [String?]()
        updates.onNoticeChange = { reminders.append($0) }
        updates.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(list)
        await settle { updates.announcement == "1.10.0" }
        expect(reminders == ["1.10.0"] && updates.shouldNotify("1.10.0"), "Background release prompts once")
        updates.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(list)
        await settle { reminders.count == 2 }
        expect(reminders == ["1.10.0", "1.10.0"] && updates.shouldNotify("1.10.0"),
               "Retry an unacknowledged notice on the next successful poll")
        updates.markNotified("1.10.0")
        expect(!updates.shouldNotify("1.10.0"), "Do not repeat an accepted system notification")
        updates.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(list)
        // A second quiet request cannot enter the gate until the first result was applied.
        await settle {
            updates.check(quietly: true)
            return await gate.waiting != nil
        }
        expect(reminders.count == 2, "An accepted notice is not retried on the same release")
        await gate.finish(none)
        await settle { updates.release == nil }
        expect(reminders == ["1.10.0", "1.10.0", nil], "Withdrawal clears the accepted release")
        updates.stop()
        let restart = ApplicationUpdates(defaults: prefs, version: current.text, enabled: { true },
                                         online: { true }, feed: { await gate.fetch() })
        restart.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(list)
        await settle { restart.phase == .available }
        expect(!restart.shouldNotify("1.10.0") && restart.announcement != nil, "Restart preserves notification receipt")
        restart.dismissAnnouncement()
        expect(restart.announcement == nil && restart.release == item, "Hide only the reminder, not the update")
        let again = ApplicationUpdates(defaults: prefs, version: current.text, enabled: { true },
                                      online: { true }, feed: { await gate.fetch() })
        again.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(list)
        await settle { again.phase == .available }
        expect(again.announcement == nil, "Dismissal survives restart")
        let later = try JSONSerialization.data(withJSONObject: [entry("1.11.0")])
        again.check(quietly: true)
        await settle { await gate.waiting != nil }
        await gate.finish(later)
        await settle { again.announcement == "1.11.0" }
        expect(again.shouldNotify("1.11.0"), "A newer release may notify again")
        again.setAutomatic(false)
        expect(again.announcement == nil && again.release != nil, "Automatic opt out suppresses reminders only")
        again.stop()

        let historySuite = suite + ".history"
        let saved = UserDefaults(suiteName: historySuite)!
        defer { saved.removePersistentDomain(forName: historySuite) }
        saved.set("1.2.1", forKey: "notifiedUpdateVersion")
        saved.set("1.2.2", forKey: "dismissedUpdateVersion")
        var notices = [String]()
        func makeUpdates() -> ApplicationUpdates {
            let model = ApplicationUpdates(defaults: saved, version: current.text, enabled: { true },
                                           online: { true }, feed: { await gate.fetch() })
            model.onNoticeChange = { if let version = $0 { notices.append(version) } }
            return model
        }
        func present(_ version: String, to model: ApplicationUpdates, quietly: Bool = true) async throws {
            let data = try JSONSerialization.data(withJSONObject: [entry(version)])
            model.check(quietly: quietly)
            await settle { await gate.waiting != nil }
            await gate.finish(data)
            await settle { model.release?.version.text == version && model.phase == .available }
        }
        let history = makeUpdates()
        for version in ["1.4.0", "1.3.0"] {
            try await present(version, to: history)
            expect(history.shouldNotify(version), "A previously unseen stable release can notify")
            history.markNotified(version)
        }
        for version in ["1.4.0", "1.3.0"] {
            try await present(version, to: history)
            expect(history.announcement == version && !history.shouldNotify(version),
                   "A returning release keeps its in-app reminder without a second system notification")
            history.dismissAnnouncement()
        }
        expect(saved.string(forKey: "notifiedUpdateVersion") == "1.3.0" &&
               saved.string(forKey: "dismissedUpdateVersion") == "1.3.0", "Earlier builds can read the latest receipts")
        history.stop()
        let restored = makeUpdates()
        try await present("1.2.1", to: restored)
        expect(restored.announcement == "1.2.1" && !restored.shouldNotify("1.2.1"), "Keep a legacy receipt")
        for version in ["1.2.2", "1.4.0", "1.3.0"] {
            try await present(version, to: restored)
            expect(restored.announcement == nil && !restored.shouldNotify(version), "Keep every dismissal after restart")
        }
        expect(notices == ["1.4.0", "1.3.0"], "Returning releases do not request repeat delivery")
        try await present("1.5.0", to: restored)
        try await present("1.4.0", to: restored)
        restored.markNotified("1.5.0")
        try await present("1.5.0", to: restored)
        expect(restored.shouldNotify("1.5.0") && notices == ["1.4.0", "1.3.0", "1.5.0", "1.5.0"],
               "A failed delivery stays retryable and a stale completion cannot acknowledge it")
        try await present("1.4.0", to: restored, quietly: false)
        expect(restored.release != nil && restored.announcement == nil, "Manual checks still show a dismissed release")
        restored.stop()

        let isolated = PanelSession(AppModel(client: PanelFixture(), isolated: true, readOnly: true))
        isolated.updates.start()
        isolated.updates.check()
        expect(!isolated.updates.permitted && isolated.updates.phase == .idle, "No update actions in isolated mode")

        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        let fm = FileManager.default
        defer { try? fm.removeItem(at: root) }
        func fixture(_ name: String, rejectRestored: Bool = false) throws -> StagedMacUpdate {
            let folder = root.appendingPathComponent(name)
            let old = folder.appendingPathComponent("old.app"), new = folder.appendingPathComponent("next.app")
            for (url, text) in [(old, "old"), (new, "new")] {
                try fm.createDirectory(at: url, withIntermediateDirectories: true)
                try Data(text.utf8).write(to: url.appendingPathComponent("payload"))
            }
            return StagedMacUpdate(installed: old, replacement: new, originalID: try AppUninstallTrash.identity(old),
                                   replacementID: try AppUninstallTrash.identity(new)) { url in
                try Task.checkCancellation()
                guard !Thread.isMainThread, !(rejectRestored && url == old),
                      try Data(contentsOf: url.appendingPathComponent("payload")) == Data("old".utf8)
                else { throw UpdateFailure.invalid }
            }
        }
        let automaticInstall = ApplicationUpdates(defaults: prefs, version: current.text, enabled: { true },
                                                   online: { true }, feed: { list })
        automaticInstall.check()
        await settle { automaticInstall.phase == .available }
        let staged = try fixture("automatic")
        var readyChecks = 0
        automaticInstall.downloadAndInstall(fetch: { _, progress in
            progress(48)
            return Data("abc".utf8)
        }, prepare: { _, _ in staged }) {
            readyChecks += 1
            return true
        }
        expect(automaticInstall.phase == .downloading(0), "Immediate feedback on download")
        automaticInstall.downloadAndInstall(fetch: { _, _ in preconditionFailure() }, whenReady: { true })
        // The fixture is outside the running bundle, so the real final identity check must reject it.
        await settle { automaticInstall.phase == .retryInstall }
        expect(readyChecks == 1 && !automaticInstall.relaunchScheduled, "One click enters install once and rechecks identity")
        expect(!fm.fileExists(atPath: staged.replacement.path), "Rejected package cleaned up")
        automaticInstall.check()
        await settle { automaticInstall.phase == .available }
        let editing = try fixture("editing")
        automaticInstall.downloadAndInstall(fetch: { _, _ in Data() }, prepare: { _, _ in editing }) { false }
        await settle { automaticInstall.phase == .ready }
        automaticInstall.install { false }
        expect(automaticInstall.phase == .ready && fm.fileExists(atPath: editing.replacement.path),
               "A draft blocks restart and preserves the verified update")
        automaticInstall.cancel()
        expect(!fm.fileExists(atPath: editing.replacement.path), "Cancelling staged update discards it")
        let paused = FeedGate()
        automaticInstall.downloadAndInstall(fetch: { _, _ in await paused.fetch() },
                                            prepare: { _, _ in preconditionFailure() }, whenReady: { true })
        await settle { await paused.waiting != nil }
        automaticInstall.cancel()
        await paused.finish(Data())
        await Task.yield()
        expect(automaticInstall.phase == .available, "A late download cannot start installation")
        automaticInstall.stop()

        let work = try fixture("install")
        let old = work.installed
        let cancelled = Task { @MainActor in try work.exchange { preconditionFailure("Cancelled install reached relaunch") } }
        cancelled.cancel()
        do { try await cancelled.value; preconditionFailure("Cancelled install exchanged files") }
        catch is CancellationError {}
        expect(try AppUninstallTrash.identity(old) == work.originalID, "Pre-swap cancellation preserves the installation")
        try work.exchange {}
        expect(try AppUninstallTrash.identity(old) == work.replacementID, "Atomic install")
        do { try work.exchange { preconditionFailure() }; preconditionFailure() }
        catch UpdateFailure.installation { expect(true, "Reject stale identity") }

        let rollback = try fixture("rollback")
        await Task { @MainActor in
            do { try rollback.exchange { throw UpdateFailure.installation }; preconditionFailure() }
            catch {
                withUnsafeCurrentTask { $0?.cancel() }
                await rollback.recover(after: error)
            }
        }.value
        expect(try AppUninstallTrash.identity(rollback.installed) == rollback.originalID,
               "Failed scheduling restores a verified original even after cancellation")
        expect(!fm.fileExists(atPath: rollback.replacement.path), "Discard the new copy only after confirmed restoration")

        let damaged = try fixture("damaged")
        do {
            try damaged.exchange {
                try fm.removeItem(at: damaged.replacement.appendingPathComponent("payload"))
                throw UpdateFailure.installation
            }
            preconditionFailure()
        } catch { await damaged.recover(after: error) }
        expect(try Data(contentsOf: damaged.installed.appendingPathComponent("payload")) == Data("new".utf8),
               "Never restore a damaged original with an unchanged directory identity")
        expect(try AppUninstallTrash.identity(damaged.replacement) == damaged.originalID,
               "Leave the rejected backup available for recovery")

        let uncertain = try fixture("unconfirmed", rejectRestored: true)
        do { try uncertain.exchange { throw UpdateFailure.installation }; preconditionFailure() }
        catch { await uncertain.recover(after: error) }
        expect(try AppUninstallTrash.identity(uncertain.installed) == uncertain.originalID,
               "The verified original returned to its installed path")
        expect(try Data(contentsOf: uncertain.replacement.appendingPathComponent("payload")) == Data("new".utf8),
               "Keep the complete replacement when post-rollback verification fails")
    }


    private static func checkJournalRepair(disconnect: Bool) async throws {
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: folder) }
        let url = folder.appendingPathComponent("recovery.json")
        let damaged = Data("{ broken fixture".utf8)
        try damaged.write(to: url)
        let service = PanelFixture()
        await service.serve(portal)
        let model = AppModel(client: service, isolated: true, recoveryStore: url,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "first"))
        model.setMonitoringMode(.recover)
        let panel = PanelSession(model)
        panel.appear(refresh: false)
        model.errorMessage = nil
        panel.check(full: true)
        await settle { !model.busy }
        expect(!model.isOnline && panel.reading.showsResult && panel.reading.actions == [.repairJournal],
               "An offline complete check exposes a specific repair, without requiring internet access")
        expect(panel.resumeApproval() == nil && panel.reading.actions.first?.label == SharedCopy.t("workspace.panel.journalRepair"),
               "Ordinary resume is not consent to rebuild a damaged record")
        panel.draft.area = .dormitory
        panel.perform(.repairJournal, from: panel.reading, revision: model.networkRevision)
        expect(panel.form == .correct && panel.draft.area == .dormitory && model.pausedForAutomatic,
               "The actual repair action reviews the unsaved area first")
        panel.hideForm()
        panel.draft.load(model)
        let editing = panel.resumeApproval(.repairJournal)!
        panel.draft.password = "new-fixture"
        editing()
        expect(model.pausedForAutomatic && panel.draft.password == "new-fixture", "Edits invalidate the repair sheet")
        panel.draft.load(model)
        let closed = panel.resumeApproval(.repairJournal)!
        panel.dismiss()
        panel.appear(refresh: false)
        closed()
        expect(model.pausedForAutomatic, "Closing the panel invalidates its repair sheet")
        let previous = panel.resumeApproval(.repairJournal)!
        model.receivePath(usable: true, interfaces: "other", identity: NetworkIdentity(fingerprint: "other"))
        previous()
        expect(try Data(contentsOf: url) == damaged, "Changed network cannot use the previous repair approval")
        model.checkCompletelyOnce()
        await settle { !model.busy }
        if disconnect {
            let readOnly = AppModel(client: service, isolated: true, readOnly: true, recoveryStore: url,
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
            readOnly.setMonitoringMode(.recover)
            readOnly.receivePath(usable: false, interfaces: "", linkActive: false)
            expect(!LinkPresentation.read(readOnly).offers(.repairJournal) && readOnly.recoveryConfirmation == nil,
                   "Read-only mode never offers offline repair")
            let connectedApproval = panel.resumeApproval(.repairJournal)!
            model.receivePath(usable: false, interfaces: "", linkActive: false)
            connectedApproval()
            expect(try Data(contentsOf: url) == damaged, "Disconnecting invalidates consent from a previous path")
            expect(panel.reading.position == .disconnected && panel.reading.actions == [.repairJournal, .wireless]
                   && panel.reading.paused && panel.resumeApproval() == nil,
                   "A disconnected Mac can still repair a damaged record and open Wi-Fi settings")
            let paused = panel.resumeApproval(.repairJournal)!
            model.pauseAutomaticRecovery()
            paused()
            expect(!panel.reading.offers(.repairJournal) && panel.resumeApproval(.repairJournal) == nil,
                   "Repair cannot override a user pause")
            panel.setAutomatic(true)
        }
        let requests = await service.requests
        let approved = panel.resumeApproval(.repairJournal)!
        approved()
        expect(await service.requests == requests, "Rebuilding a record makes no requests")
        if disconnect {
            expect(panel.reading.actions == [.wireless], "Offline repair removes only the repair action")
            model.receivePath(usable: true, interfaces: "other", identity: NetworkIdentity(fingerprint: "other"))
        }
        let entries = try FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: nil)
        let backups = entries.filter { $0.lastPathComponent.hasPrefix("recovery-unreadable-") }
        expect(entries.count == 2 && backups.count == 1, "Panel repair makes exactly one backup. Found \(entries.count) entries and \(backups.count) backups")
        expect(try Data(contentsOf: backups[0]) == damaged, "The backup matches the entire original")
        expect(try RecoveryJournal.read(url, now: Date())?.holds == [.afterRepair], "A valid protected replacement is installed")
        expect(model.pausedForAutomatic && !model.recoveryJournalBlocked && panel.reading.actions == [.full],
               "Repair preserves monitoring and offers only checks until the deadline")
        expect(panel.resumeApproval() == nil, "The protection cannot be cleared by ordinary resume")
        model.pauseAutomaticRecovery()
        approved()
        expect(model.automaticPause?.reason == .userPaused, "Replaying the approval cannot clear a later pause")
        expect(await service.logins == 0, "The repair itself never submits credentials")

        let security = AuthenticationHold(reason: .security, origin: .global)
        try RecoveryJournal(generation: 1, holds: [security], notBefore: nil, pendingSubmission: false).write(url)
        let protected = AppModel(client: service, isolated: true, recoveryStore: url,
            isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
        protected.setMonitoringMode(.recover)
        protected.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "first"))
        protected.checkCompletelyOnce()
        await settle { !protected.busy }
        let held = PanelSession(protected)
        held.appear(refresh: false)
        expect(held.reading.actions == [.full] && held.resumeApproval(.repairJournal) == nil &&
               protected.holds == [security], "An actual security stop still offers only offline verification")
        protected.receivePath(usable: false, interfaces: "", linkActive: false)
        expect(held.reading.actions == [.wireless] && held.resumeApproval(.repairJournal) == nil,
               "A disconnected Mac cannot treat an actual security stop as a damaged record")
    }

    private static func checkRecoveryConsent() async throws {
        let root = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: false)
        defer { try? FileManager.default.removeItem(at: root) }
        let security = AuthenticationHold(reason: .security, origin: .global)
        let limited = AuthenticationHold(reason: .credentials, area: .teaching, generation: 1,
                                         origin: .candidate, rejection: RejectionKind.unspecified.rawValue)
        var password = limited
        password.rejection = RejectionKind.password.rawValue
        let service = PanelFixture()
        func panel(_ holds: [AuthenticationHold], area: CampusArea = .automatic) async throws -> PanelSession {
            let url = root.appendingPathComponent(UUID().uuidString)
            try RecoveryJournal(generation: 1, holds: holds, notBefore: nil, pendingSubmission: false).write(url)
            let model = AppModel(client: service, isolated: true, recoveryStore: url,
                isolatedCredentials: Credentials(account: "fixture", password: "demo-only"))
            model.area = area
            model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "recovery"))
            model.setMonitoringMode(.recover)
            model.authorizeCurrentNetwork()
            model.checkConnection()
            await settle { !model.busy }
            let session = PanelSession(model)
            session.appear(refresh: false)
            return session
        }
        for target in [security, limited] {
            let session = try await panel([target])
            let model = session.model
            expect(session.reading.actions == [.resume], "An eligible suspension offers explicit review")
            session.draft.area = .dormitory
            expect(session.resumeApproval() == nil && session.form == .correct && session.draft.area == .dormitory,
                   "An unsaved area goes back to the draft")
            session.hideForm()
            session.draft.load(model)
            let withEdits = session.resumeApproval()!
            session.draft.password = "pending"
            withEdits()
            expect(model.holds == [target] && session.draft.password == "pending", "Keep edits made during confirmation")
            session.draft.load(model)
            let closed = session.resumeApproval()!
            session.dismiss()
            session.appear(refresh: false)
            closed()
            expect(model.holds == [target], "Reopening cannot reuse previous consent")
            let previous = session.resumeApproval()!
            model.setAutomaticLogin(false, keepChecking: true)
            model.setAutomaticLogin(true, keepChecking: true)
            previous()
            expect(model.holds == [target], "Returning to an identical hold list does not revive old consent")
            let valid = session.resumeApproval()!
            valid()
            expect(model.holds.isEmpty, "The current confirmation releases its single target")
            model.pauseAutomaticRecovery()
            valid()
            expect(model.automaticPause?.reason == .userPaused, "A repeated callback cannot release a new pause")
        }
        for online in [false, true] {
            await service.serve(ConnectivityReport(apple: online, microsoft: online))
            for kind in [RejectionKind.unspecified, .areaMismatch, .password] {
                let hold = AuthenticationHold(reason: .credentials, area: .teaching, generation: 1,
                                              origin: .explicitArea, rejection: kind.rawValue)
                let session = try await panel([hold], area: .teaching)
                let model = session.model
                expect(session.reading.paused && session.reading.actions.contains(.update),
                       "A fixed-entry rejection keeps account correction available")
                if kind == .password {
                    expect(session.reading.actions == [.update] && session.resumeApproval() == nil,
                           "A password rejection cannot be cleared by confirmation")
                    continue
                }
                expect(session.reading.actions == [.resume, .update], "A non-password refusal can be reviewed explicitly")
                let stale = session.resumeApproval()!
                session.setAutomatic(false)
                session.setAutomatic(true)
                stale()
                expect(model.holds == [hold], "Toggling automatic login cannot release a fixed-entry refusal")
                let review = session.resumeApproval()!
                expect(model.holds == [hold], "Opening review alone does not release the refusal")
                review()
                expect(model.holds.isEmpty, "Explicit review releases the fixed-entry refusal")
            }
        }
        for rejection in ["password", "account", "invalidCredentials", "", "unknown"] {
            var hold = password
            hold.rejection = rejection
            let session = try await panel([hold])
            expect(session.reading.actions == [.update] && session.resumeApproval() == nil,
                   "A refused account cannot be resumed as an ordinary single-entry pause")
            expect(!session.model.pausedForAutomatic && session.model.holds == [hold],
                   "The unaffected entry remains eligible for automatic selection")
        }
        let mixed = try await panel([password, security])
        let review = mixed.resumeApproval()!
        review()
        expect(mixed.model.holds == [password] && mixed.reading.actions == [.update],
               "Reviewing a security stop does not release an independent password refusal")
        let changed = try await panel([security])
        let old = changed.resumeApproval()!
        changed.model.receivePath(usable: true, interfaces: "next", identity: NetworkIdentity(fingerprint: "next"))
        old()
        expect(changed.model.holds == [security], "A different network needs a new confirmation")
        expect(await service.logins == 0, "No confirmation submits credentials")
    }

    private static func retryIdentification() async {
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true, readOnly: true, networkInformationReader: {
            PathObservation(usable: true, interfaces: "fixture-wifi", constrained: false,
                continuity: NetworkContinuitySnapshot(identity: NetworkIdentity(fingerprint: "fixture-a"), linkActive: true))
        })
        let session = PanelSession(model)
        session.visible = true
        expect(!session.needsConnectionRetry, "Wait for the initial system observation before offering a retry")
        model.receivePath(usable: false, interfaces: "", linkActive: false)
        expect(!session.needsConnectionRetry, "No identification action on a disconnected Mac without evidence")
        model.receivePath(usable: true, interfaces: "fixture-wifi")
        expect(session.needsConnectionRetry && !session.canRetryConnection(split: false), "Only the open details can retry")
        let revision = model.networkRevision
        session.switchSection(.history)
        expect(!session.canRetryConnection(split: false) && session.canRetryConnection(split: true),
               "Side-by-side history keeps the visible connection action available")
        session.switchSection(.details)
        expect(session.canRetryConnection(split: false) && !session.connectionIssue.isEmpty, "Unresolved connection has a reason and a retry")
        session.retryConnection(revision: revision &+ 1)
        expect(!model.networkInformationRefreshing, "Obsolete details cannot start another read")
        session.retryConnection(revision: revision)
        expect(model.networkInformationRefreshing && !session.canRetryConnection(split: false), "Retry disables while reading")
        await settle { !model.networkInformationRefreshing }
        expect(model.physicalNetworkIdentified && !session.needsConnectionRetry, "Retry updates the path and retires the action")
        expect(!model.currentNetworkAuthorized && model.lastCheckedAt == nil, "A retry is neither a grant nor an internet result")
        expect(await service.logins == 0, "A read-only retry sends no credentials")
        let failed = AppModel(client: service, isolated: true, networkInformationReader: { throw CocoaError(.fileReadUnknown) })
        failed.receivePath(usable: true, interfaces: "fixture")
        let second = PanelSession(failed)
        second.visible = true
        second.switchSection(.details)
        second.retryConnection(revision: failed.networkRevision)
        await settle { !failed.networkInformationRefreshing }
        expect(second.connectionIssue == SharedCopy.t("env.identification.readFailed") && second.canRetryConnection(split: false),
               "Read failure keeps the retry next to its explanation")
        failed.receivePath(usable: true, interfaces: "fixture-new", identity: NetworkIdentity(fingerprint: "fixture-b"))
        expect(!failed.connectionReadFailed && !second.needsConnectionRetry, "A new attachment clears the old error")
    }

    private static func checkWalkthrough() async {
        let domain = "test.panel.guide." + UUID().uuidString
        let storage = UserDefaults(suiteName: domain)!
        defer { storage.removePersistentDomain(forName: domain) }
        func first() -> Bool { WalkStop.firstLaunch(defaults: storage, returning: false) }
        expect(first(), "Show a new user the status item first")
        expect(!WalkStop.firstLaunch(defaults: nil, returning: false), "No automatic guide in a read-only session")
        expect(!WalkStop.firstLaunch(defaults: storage, returning: true), "Preserve existing accounts and history")
        storage.set(true, forKey: "offeredAccount")
        expect(!first(), "Respect a previous account prompt")
        storage.removeObject(forKey: "offeredAccount")
        for status in [TutorialState.Status.skipped, .completed] {
            TutorialState.setStatus(status, storage)
            expect(!first(), "Never repeat a dismissed guide on startup")
        }
        let stops = WalkStop.allCases
        expect(stops.first == .menu && stops.last == .general, "Start at the menu bar and end at the replay control")
        expect(stops.compactMap(\.station) == PanelStation.allCases, "Show each connection layer")
        expect(stops.compactMap(\.pane) == [.account, .account, .probe, .general], "Show sign-in, Wi-Fi, checks and general")
        for (index, stop) in stops.enumerated() {
            expect(stop.index == index && !stop.advance.isEmpty, "Bidirectional guide order")
            for key in [stop.rawValue, stop.rawValue + "Body"] {
                expect(!stop.text(key).hasPrefix("workspace.") && !stop.text(key).isEmpty, "All steps have native copy")
            }
        }
        for pane in PreferencePane.allCases {
            expect(pane.guideStop.pane == pane, "Settings tabs point back to their own hints")
        }
        for station in PanelStation.allCases {
            let stop = WalkStop(rawValue: station.rawValue)!
            expect(!stop.text(stop.rawValue + "Wide").hasPrefix("workspace."), "Two-column windows have their own guidance")
        }
        let icons = PanelWalkthrough.symbols
        expect(icons.map(\.0) == [.connected, .active, .unknown, .cut, .disconnected], "All five real menu marks in the key")
        for (_, key) in icons {
            expect(!WalkStop.menu.text(key).hasPrefix("workspace."), "Each mark has a name")
        }
        let note = CGSize(width: 276, height: 140)
        for visible in [CGRect(x: -1680, y: 120, width: 1680, height: 900),
                        CGRect(x: 20, y: 60, width: 960, height: 620),
                        CGRect(x: 0, y: 0, width: 600, height: 850)] {
            for x in [visible.minX, visible.midX - 150, visible.maxX - 300] {
                let box = CGRect(x: x, y: visible.maxY - 320, width: 300, height: 312)
                for y in [box.minY + 9, box.maxY - 32] {
                    let button = CGRect(x: box.minX + 16, y: y, width: 88, height: 22)
                    let layout = WalkPlacement(target: button, parent: box, visible: visible, size: note)
                    expect(visible.contains(layout.frame) && !layout.frame.intersects(box), "Note stays beside the controls")
                    expect(button.insetBy(dx: -6, dy: -6).contains(layout.tip), "Connector ends beside its target")
                    expect(layout.frame.insetBy(dx: -1, dy: -1).contains(layout.joint), "Connector touches the note")
                }
                let icon = CGRect(x: x + 8, y: visible.maxY, width: 25, height: 24)
                let menu = WalkPlacement(target: icon, parent: nil, visible: visible, size: note)
                expect(menu.vertical && visible.contains(menu.frame) && menu.tip.x == icon.midX, "Point at the visible status mark")
            }
        }

        let toolbar = WalkPlacement(target: CGRect(x: 725, y: 630, width: 83, height: 22),
                                    parent: CGRect(x: 180, y: 250, width: 780, height: 450),
                                    visible: CGRect(x: 0, y: 0, width: 1440, height: 900),
                                    size: note, stop: .automatic)
        expect(toolbar.detour < -15, "The connector goes under adjacent toolbar actions")
        let service = PanelFixture()
        let session = PanelSession(AppModel(client: service, isolated: true))
        session.walkthrough.follow(.history)
        expect(!session.walkthrough.active, "Ordinary navigation cannot restart a guide")
        session.showForm(.setup)
        session.draft.account = "fixture"
        session.draft.password = "fixture-draft"
        session.draft.revealPassword(in: UUID())
        session.hideForm(markOffered: false)
        expect(!session.draft.revealed && session.draft.complete && !session.model.hasSavedCredentials,
               "Moving to the next hint preserves a private draft without saving it")
        expect(await service.requests == (0, 0, 0), "Guide presentation does not start connection work")
    }

    private static func checkIndicator() async {
        let service = PanelFixture()
        var offset: TimeInterval = 0
        let model = AppModel(client: service, isolated: true, now: { Date().addingTimeInterval(offset) })
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "one"))
        expect(LinkPresentation.read(model).symbol == .unknown, "An attached path alone is not a successful check")
        model.checkConnection()
        await settle { !model.busy }
        expect(LinkPresentation.read(model).symbol == .connected, "Fresh success joins the line")
        offset = ConnectivityPresentation.lifetime
        let expired = LinkPresentation.read(model)
        expect(expired.symbol == .unknown && !expired.showsResult && expired.time != nil, "Expired success keeps history only")
        offset = 0
        model.setWebsiteStrategy(.direct)
        let cleared = LinkPresentation.read(model)
        expect(cleared.symbol == .unknown && cleared.time == nil && !cleared.showsResult
               && cleared.title == SharedCopy.t("status.idle.headline"), "A discarded result cannot imply recent failure")
        await service.serve(portal, pause: true)
        model.checkConnection()
        await settle { await service.waiting }
        expect(LinkPresentation.read(model).symbol == .active, "Pending check has a moving mark")
        await service.release()
        await settle { !model.busy }
        expect(LinkPresentation.read(model).symbol == .cut, "Failed check breaks the line")
        model.receivePath(usable: false, interfaces: "", linkActive: false)
        expect(LinkPresentation.read(model).symbol == .disconnected, "No physical attachment uses the short mark")
        let mark = StatusMark(symbol: .unknown, shape: .resting)
        expect(mark.center.x - mark.radius - mark.strand.currentPoint.x > 4, "Unknown status has a visible gap")
    }

    static func main() async throws {
        await checkIndicator()
        await checkWalkthrough()
        await checkPassiveNavigation()
        await checkSearchNavigation()
        await retryIdentification()
        try await checkJournalRepair(disconnect: false)
        try await checkJournalRepair(disconnect: true)
        try await checkRecoveryConsent()
        try await checkUpdates()
        checkMenuAndMotion()
        try await checkWithoutLogin()
        let editor = PanelSession(AppModel(client: PanelFixture(), isolated: true))
        expect(!PanelController.closePreferencesOnEscape(editor, editingText: true), "Untouched field owns Escape")
        editor.draft.account = "fixture"
        expect(PanelController.closePreferencesOnEscape(editor, editingText: true), "Account edits must reach close confirmation")
        editor.preferences.tab = .probe
        expect(!PanelController.closePreferencesOnEscape(editor, editingText: true), "Website editing retains Escape")
        expect(PanelController.closePreferencesOnEscape(editor, editingText: false), "Escape outside editors requests close")
        await checkRequestOwnership()
        await checkAutomaticReceipt()
        await checkPartialReceipts()
        await checkDismissedNetwork()
        await checkWebsiteLoginOffers()
        await checkComparisonAccessibility()
        await checkPasswordEditors()
        checkDisconnectedActions()
        checkPreferenceTransitions()
        try checkNetworkNames()
        notifications()
        timeline()
        await ordinaryRouter()
        await permitOnlyThisAttachment()
        let service = PanelFixture()
        let model = AppModel(client: service, isolated: true)
        let session = PanelSession(model)
        expect(!session.enabled && !session.allowsNotifications && !model.canUninstallApplication, "No account or external actions")
        expect(session.reading.actions.isEmpty && !session.reading.showsResult, "Unknown path is not success")
        expect(model.monitoringMode == .manual && !session.backgroundChecks,
               "A new manual session cannot claim it is already checking in the background")
        session.setAutomatic(true)
        expect(session.form == .setup && !session.enabled, "Automatic recovery requires saved credentials")
        expect(!session.showsLoginArea, "First setup keeps automatic selection implicit")
        session.draft.account = "fixture"
        session.draft.password = "demo-only"
        let embeddedEditor = UUID(), settingsEditor = UUID()
        session.draft.revealPassword(in: embeddedEditor)
        expect(session.draft.revealOwner == embeddedEditor, "Only one editor owns password visibility")
        session.draft.revealPassword(in: settingsEditor)
        session.draft.hidePassword(in: embeddedEditor)
        expect(session.draft.revealOwner == settingsEditor, "Dismissal of a second editor cannot change the active editor")
        session.draft.password = ""
        session.draft.revealPassword(in: settingsEditor)
        expect(!session.draft.revealed, "An empty password cancels a reveal and refuses stale actions")
        session.draft.password = "demo-only"
        expect(!session.draft.revealed, "Re-entering the password remains masked")
        session.draft.revealPassword(in: embeddedEditor)
        expect(session.draft.revealed, "Visible password can be dismissed")
        expect(session.escape() && !session.draft.revealed && session.draft.account == "fixture", "Dismiss keeps hidden draft")
        expect(!model.hasSavedCredentials && model.account.isEmpty, "Nothing persisted by dismissal")
        session.appear(refresh: false)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "a"))
        session.showForm(.setup)
        session.dismiss()
        session.applyForm(login: false)
        expect(session.form == .setup && !session.enabled && !model.hasSavedCredentials && session.draft.account == "fixture",
               "A stale form action during dismissal cannot save or discard a draft")
        session.appear(refresh: false)
        model.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "b"))
        session.applyForm(login: false)
        expect(!model.hasSavedCredentials && !session.enabled && session.draft.failure != nil, "A network change invalidates setup")
        session.applyForm(login: false)
        expect(session.enabled && model.hasSavedCredentials && session.form == nil, "Explicit opt-in saves the draft")
        expect(PanelController.quitAction(session, fromMenu: true) == .stopMonitoring &&
               PanelController.quitAction(session, fromMenu: false) == .proceed,
               "An explicit quit warns about login while a clean external exit proceeds")
        expect(await service.logins == 0, "No submission from editing")
        session.setAutomatic(false)
        expect(!session.enabled && model.pausedForAutomatic && session.backgroundChecks, "Off is a user pause with checks enabled")
        session.draft.area = .dormitory
        session.setAutomatic(true)
        expect(session.form == .setup && session.showsLoginArea && session.hasPendingEdits && !session.readyToInstall,
               "Enabling login exposes the pending area without saving it or enabling updates")
        session.hideForm()
        session.draft.load(model)
        session.draft.account = "another"
        expect(PanelController.quitAction(session, fromMenu: false) == .unsaved, "Account edits require confirmation")
        expect(PanelController.quitAction(session, fromMenu: false, discard: true) == .proceed &&
               PanelController.quitAction(session, fromMenu: false) == .unsaved, "Discard consent applies only to the confirmed attempt")
        expect(session.report.beginChoosing() && PanelController.quitAction(session, fromMenu: false, discard: true) == .progress,
               "A new export takes priority over an earlier quit confirmation")
        session.cancelExport()
        expect(PanelController.quitAction(session, fromMenu: true) == .unsaved && session.draft.account == "another",
               "Cancelling an export leaves draft protection active")
        session.setAutomatic(true, fromPreferences: true)
        expect(!session.enabled && session.draft.failure != nil && model.account == "fixture", "An unsaved edit cannot arm the previous account")
        session.draft.load(model)
        session.preferences.websiteInput = "example.org"
        expect(PanelController.quitAction(session, fromMenu: false) == .unsaved, "Website edits also need confirmation")
        session.preferences.websiteInput = ""
        session.setBackground(false)
        expect(model.monitoringMode == .manual && !session.backgroundChecks, "Turning background checks off")
        session.setBackground(true)
        expect(model.monitoringMode == .observe && session.backgroundChecks && !model.canAuthenticate, "Observe never grants login")
        let reopened = PanelSession(model)
        reopened.appear(refresh: false)
        reopened.requestLogin()
        expect(!reopened.enabled && model.monitoringMode == .observe && !model.canAuthenticate, "Observe remains read-only without consent")
        do {
            let client = PanelFixture()
            let observed = AppModel(client: client, isolated: true,
                isolatedCredentials: Credentials(account: "fixture-a", password: "demo-only"))
            observed.setMonitoringMode(.observe)
            observed.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "one"))
            let panel = PanelSession(observed)
            panel.appear(refresh: false)
            func approval() -> () -> Void {
                guard let approve = panel.manualLoginApproval() else { fatalError("Expected manual consent") }
                return approve
            }
            func save(_ account: String, _ password: String = "demo-only", _ area: CampusArea = .automatic) {
                panel.draft.account = account
                panel.draft.password = password
                panel.draft.area = area
                expect(panel.draft.save(observed), "Saved an isolated preference change")
            }
            let original = approval()
            save("fixture-b")
            original()
            expect(!observed.busy && !observed.canAuthenticate, "Consent for one account cannot submit a replacement")
            save("fixture-a")
            original()
            expect(!observed.busy && !observed.canAuthenticate, "Restoring the account cannot revive old consent")
            let priorPassword = approval()
            save("fixture-a", "changed-fixture")
            priorPassword()
            expect(!observed.canAuthenticate, "A password change revokes consent")
            let priorArea = approval()
            save("fixture-a", "changed-fixture", .dormitory)
            priorArea()
            expect(!observed.canAuthenticate, "An area change revokes consent")
            save("fixture-a", "changed-fixture")
            priorArea()
            expect(!observed.canAuthenticate, "Returning to the same area cannot revive consent")
            let priorNetwork = approval()
            observed.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: "two"))
            priorNetwork()
            expect(!observed.canAuthenticate, "Consent belongs to the displayed network")
            let dismissed = approval()
            panel.dismiss()
            dismissed()
            expect(!observed.canAuthenticate, "Closing revokes outstanding consent")
            panel.appear(refresh: false)
            panel.draft.account = "unsaved-fixture"
            let review = approval()
            panel.draft.load(observed)
            review()
            expect(panel.form == .login && !observed.busy && !panel.enabled,
                   "Reverting another window's draft still requires review before login")
            expect(await client.logins == 0, "No stale consent submitted credentials")
            panel.hideForm()
            observed.setMonitoringMode(.observe)
            await client.serve(online, pause: true)
            let current = approval()
            current()
            await settle { await client.waiting }
            expect(observed.busy && observed.canAuthenticate && !panel.enabled,
                   "Current consent admits the manual preflight without enabling automatic login")
            await client.release()
            await settle { !observed.busy }
            observed.setMonitoringMode(.observe)
            current()
            expect(!observed.canAuthenticate && !observed.busy, "Consumed consent cannot be replayed")
        }
        model.enableManualLoginWhileObserving()
        expect(!reopened.enabled && model.canAuthenticate && model.pausedForAutomatic, "Consent only enables manual login")
        session.setAutomatic(true)
        expect(session.enabled, "Explicit choice removes user pause")
        session.switchSection(.history)
        session.history.select(UUID())
        session.history.search(true)
        session.showForm(.correct)
        expect(session.escape() && session.history.searching, "Escape closes only the form")
        expect(session.escape() && session.history.selected != nil, "Escape closes search")
        expect(session.escape() && session.lower == .history, "Escape clears selection")
        expect(session.escape() && session.lower == nil && !session.escape(), "Last escape delegates to the window")
        session.detached = true
        session.switchSection(.details)
        session.history.search(true)
        session.history.select(UUID())
        expect(session.showsHistory(width: 560) && !session.showsHistory(width: 559), "Split uses the actual viewport width")
        expect(session.escape(width: 560) && !session.history.searching && session.history.selected != nil,
               "Search closes first when history shares the details window")
        expect(session.escape(width: 680) && session.history.selected == nil && session.lower == .details,
               "A wide window clears the selected row before collapsing")
        session.history.select(UUID())
        expect(session.escape(width: 300) && session.lower == nil && session.history.selected != nil,
               "A hidden history selection does not consume Escape in narrow details")
        session.history.select(nil)
        session.detached = false
        session.draft.account = String(repeating: "a", count: 260)
        expect(!session.draft.save(model) && model.account == "fixture", "Validation leaves saved values alone")
        session.draft.load(model)
        await service.serve(online, pause: true)
        session.check(full: true)
        await settle { await service.waiting }
        session.check(full: true)
        expect(model.busy && session.reading.isActive, "A rapid second click cannot cancel the request")
        for section in [PanelSection.history, .details] {
            session.switchSection(section)
            expect(session.escape() && session.lower == nil && model.busy,
                   "Going back from an expanded section leaves the in-flight probe alone")
        }
        session.draft.account = "unsaved"
        expect(model.busy && !session.draft.save(model), "Draft cannot interrupt a check")
        await service.release()
        await settle { !model.busy }
        expect(session.reading.position == .connected && model.probeMode == .quick && model.lastProbeMode == .complete, "Full request leaves preferred scope alone")
        expect(PanelNoticeGate.message(session.reading) == nil, "Healthy connection remains quiet")
        session.draft.load(model)
        let partial = ConnectivityReport(appleResult: .init(state: .success, elapsed: 0.1),
                                         microsoftResult: .init(state: .timeout, elapsed: 1), mode: .complete)
        await service.serve(partial)
        model.checkCompletelyOnce()
        await settle { !model.busy }
        guard let context = model.partialLoginConfirmation() else { preconditionFailure("Partial result should offer an ordinary login") }
        expect(!model.canContinueForcedLogin(context), "Partial evidence cannot authorize force")
        model.connectEvenIfOnline(confirmation: context)
        expect(!model.busy, "Wrong confirmation type is ignored")
        await service.serve(online)
        model.connectAfterPartialCheck(context)
        await settle { !model.busy }
        expect(await service.logins == 0, "New successful check avoids a needless submission")
        await service.serve(partial)
        model.checkCompletelyOnce()
        await settle { !model.busy }
        model.connectAfterPartialCheck(context)
        expect(!model.busy, "A later identical result invalidates old consent")
        guard let beforeChange = model.partialLoginConfirmation() else { preconditionFailure("Missing confirmation") }
        model.receivePath(usable: true, interfaces: "other", identity: NetworkIdentity(fingerprint: "c"))
        model.connectAfterPartialCheck(beforeChange)
        expect(!model.busy, "Path change invalidates consent")
        await service.serve(portal)
        model.checkConnection()
        await settle { !model.busy }
        let offline = session.reading
        expect(offline.actions.contains(.login) && offline.position == .campus, "A portal is distinct from a timeout")
        let revision = model.networkRevision
        model.receivePath(usable: false, interfaces: "", identity: nil, linkActive: false)
        session.perform(.login, from: offline, revision: revision)
        expect(await service.logins == 0 && !model.busy, "Detached controls cannot submit")
        expect(session.reading.position == .disconnected, "Disconnected link")
        await model.deleteSavedCredentials()
        session.draft.load(model)
        expect(!session.enabled && !session.draft.complete, "Removing credentials leaves login off")
        session.draft.account = "replacement"
        session.draft.password = "demo-only"
        expect(session.draft.save(model) && !session.enabled, "Saving a replacement alone cannot re-enable recovery")
        let safe = PanelSession(AppModel(client: service, isolated: true, readOnly: true))
        safe.setAutomatic(true)
        safe.requestLogin()
        safe.showForm(.setup)
        expect(!safe.enabled && safe.form == nil && !safe.mayEdit && !safe.allowsNotifications, "Read-only controls")
        expect(await service.logins == 0, "No unintended login")
        print("PASS: \(checks) panel, timeline and interaction checks")
    }
}
