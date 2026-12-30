import Foundation
import Darwin

/// Non-cooperative captures deliberately return after cancellation. The model,
/// rather than cancellation of this fake, must reject their obsolete ownership.
private actor ManualContextReader {
    private(set) var calls = 0
    private var pending: [Int: CheckedContinuation<PathObservation, Error>] = [:]
    private var observers: [Int: [CheckedContinuation<Void, Never>]] = [:]
    func read() async throws -> PathObservation {
        calls += 1
        let id = calls
        return try await withCheckedThrowingContinuation { continuation in
            pending[id] = continuation
            observers.removeValue(forKey: id)?.forEach { $0.resume() }
        }
    }
    func waitForCall(_ id: Int) async {
        if pending[id] != nil { return }
        await withCheckedContinuation { observers[id, default: []].append($0) }
    }
    func complete(_ id: Int, with observation: PathObservation) {
        guard let continuation = pending.removeValue(forKey: id) else { fatalError("Missing fake manual read") }
        continuation.resume(returning: observation)
    }
    func fail(_ id: Int) {
        guard let continuation = pending.removeValue(forKey: id) else { fatalError("Missing fake manual read") }
        continuation.resume(throwing: CocoaError(.fileReadUnknown))
    }
}

private actor ManualContextService: ConnectionService {
    enum Phase: String, Hashable, Sendable { case probe, preflight, submission, confirmation }
    struct Snapshot {
        let probes: [CampusPhysicalRoute]
        let discoveries: [CampusPhysicalRoute]
        let submissions: [CampusPhysicalRoute]
    }
    private var route: CampusPhysicalRoute?
    private var online = ["en0": true, "en12": true]
    private var partial = false
    private var probes: [CampusPhysicalRoute] = []
    private var discoveries: [CampusPhysicalRoute] = []
    private var submissions: [CampusPhysicalRoute] = []
    private var acceptedInterfaces: Set<String> = []
    private var gatedPhase: Phase?
    private var pendingPhases: [Phase: CheckedContinuation<Void, Never>] = [:]
    private var phaseObservers: [Phase: [CheckedContinuation<Void, Never>]] = [:]
    func setOnline(_ value: Bool, interface: String = "en0") { online[interface] = value }
    func setPartial() { partial = true }
    func pause(_ phase: Phase) { gatedPhase = phase }
    func waitForPhase(_ phase: Phase) async {
        if pendingPhases[phase] != nil { return }
        await withCheckedContinuation { phaseObservers[phase, default: []].append($0) }
    }
    func release(_ phase: Phase) {
        guard let continuation = pendingPhases.removeValue(forKey: phase) else { fatalError("Missing fake credential phase") }
        continuation.resume()
    }
    private func suspendIfRequested(_ phase: Phase) async {
        guard gatedPhase == phase else { return }
        gatedPhase = nil
        await withCheckedContinuation { continuation in
            pendingPhases[phase] = continuation
            phaseObservers.removeValue(forKey: phase)?.forEach { $0.resume() }
        }
    }
    func setExpectedPhysicalRoute(_ value: CampusPhysicalRoute?) -> Bool { route = value; return value != nil }
    func resetConnections() { route = nil }
    private func bound() -> CampusPhysicalRoute {
        guard let route, ["en0", "en12"].contains(route.interfaceName) else { fatalError("Unbound fake manual request") }
        return route
    }
    func probe() async -> ConnectivityReport {
        let captured = bound(); probes.append(captured)
        await suspendIfRequested(.probe)
        let result = online[captured.interfaceName] == true
        if acceptedInterfaces.contains(captured.interfaceName) { await suspendIfRequested(.confirmation) }
        return ConnectivityReport(apple: result, microsoft: result && !partial)
    }
    func discoverCampus(area: CampusArea) async -> CampusDiscovery {
        discoveries.append(bound())
        return CampusDiscovery(teaching: .confirmed, dormitory: .notChecked, teachingClientBound: true)
    }
    func attemptLogin(credentials: Credentials, area: CampusArea) async -> LoginAttempt {
        await attemptLogin(credentials: credentials, area: area, requireBoundClientConfiguration: false)
    }
    func attemptLogin(credentials: Credentials, area: CampusArea, requireBoundClientConfiguration: Bool) async -> LoginAttempt {
        precondition(credentials.account == "manual-context-fixture-account"
            && credentials.password == "manual-context-fixture-password" && area == .teaching,
            "Only fake single-area credentials may be submitted")
        let captured = bound()
        await suspendIfRequested(.preflight)
        guard !Task.isCancelled, captured == route else { return LoginAttempt(outcome: .cancelled) }
        submissions.append(captured)
        await suspendIfRequested(.submission)
        online[captured.interfaceName] = true
        acceptedInterfaces.insert(captured.interfaceName)
        return .success("Manual context fixture accepted")
    }
    func confirmedCampusArea(area: CampusArea) async -> CampusArea? { fatalError("Use staged fake discovery") }
    func login(credentials: Credentials, area: CampusArea) async throws -> String { fatalError("Use classified fake attempts") }
    func snapshot() -> Snapshot { Snapshot(probes: probes, discoveries: discoveries, submissions: submissions) }
}

private actor ManualContextWaiter {
    private var calls: [Int] = []
    private var pending: [Int: CheckedContinuation<Void, Error>] = [:]
    private var observers: [Int: [CheckedContinuation<Void, Never>]] = [:]
    func sleep(_ seconds: Int) async throws {
        calls.append(seconds)
        let id = calls.count
        try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { continuation in
                pending[id] = continuation
                observers.removeValue(forKey: id)?.forEach { $0.resume() }
            }
        } onCancel: { Task { await self.cancel(id) } }
    }
    private func cancel(_ id: Int) { pending.removeValue(forKey: id)?.resume(throwing: CancellationError()) }
    func waitForCall(_ id: Int) async {
        if calls.count >= id { return }
        await withCheckedContinuation { observers[id, default: []].append($0) }
    }
    func release(_ id: Int) {
        guard let continuation = pending.removeValue(forKey: id) else { fatalError("Missing fake monitoring wait") }
        continuation.resume()
    }
    func delays() -> [Int] { calls }
}

@MainActor private final class ManualContextClock {
    var date = Date(timeIntervalSince1970: 1_800_000_000)
    var monotonic: TimeInterval = 1_000
    func advance(_ seconds: TimeInterval) { date.addTimeInterval(seconds); monotonic += seconds }
}

@main @MainActor
struct ManualNetworkContextAppModelTests {
    private static var assertions = 0
    private static func check(_ value: Bool, _ message: String) {
        precondition(value, "FAIL: " + message); assertions += 1; print("PASS: " + message)
    }
    private static func folder() throws -> URL {
        let url = FileManager.default.temporaryDirectory.appendingPathComponent("szu-manual-context-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: url, withIntermediateDirectories: true)
        return url
    }
    private static func route(_ wired: Bool, primary: Bool = true) -> CampusPhysicalRoute {
        let descriptor = NetworkDescriptor(kind: wired ? "ethernet" : "wifi", raw: [
            "gw": wired ? "a4:5e:60:93:19:02" : "a4:5e:60:93:19:01",
            "gwip": wired ? "198.51.100.1" : "192.0.2.1",
            "net": wired ? "198.51.100.0/24" : "192.0.2.0/24",
            "dhcp": wired ? "198.51.100.2" : "192.0.2.2",
            "dns": wired ? "198.51.100.53" : "192.0.2.53"])
        return CampusPhysicalRoute(interfaceName: wired ? "en12" : "en0", interfaceIndex: wired ? 12 : 1,
            addresses: [wired ? "198.51.100.12" : "192.0.2.11"],
            dnsServers: [wired ? "198.51.100.53" : "192.0.2.53"],
            identity: wired ? "manual-fixture-ethernet" : "manual-fixture-wifi",
            serviceID: wired ? "manual-fixture-wired-service" : "manual-fixture-wifi-service",
            descriptor: descriptor, isSystemPrimary: primary)
    }
    private static func path(_ wired: Bool, constrained: Bool = false) -> PathObservation {
        let candidates = wired ? [route(false, primary: false), route(true)] : [route(false)]
        var continuity = NetworkContinuitySnapshot(identity: NetworkIdentity(fingerprint: wired ? "manual-topology-wired" : "manual-topology-wifi"), linkActive: true)
        continuity.requiresPhysicalBinding = true; continuity.hasUsablePhysicalLink = true; continuity.tunnel = true
        continuity.systemPhysicalLabel = wired ? "有线 en12" : "Wi-Fi en0"
        continuity.connectedPhysicalLabels = candidates.map { $0.interfaceName }
        return PathObservation(usable: true, interfaces: "manual fixture topology", constrained: constrained,
            continuity: continuity, physicalCandidates: candidates)
    }
    private static func fixture(_ root: URL, reader: ManualContextReader, service: ManualContextService,
                                clock providedClock: ManualContextClock? = nil, waiter: ManualContextWaiter? = nil,
                                constrained: Bool = false) -> AppModel {
        let clock = providedClock ?? ManualContextClock()
        let sleep: (@Sendable (Int) async throws -> Void)?
        if let waiter { sleep = { seconds in try await waiter.sleep(seconds) } }
        else { sleep = nil }
        let model = AppModel(client: service, isolated: true, now: { providedClock?.date ?? Date() }, monotonicNow: { clock.monotonic },
            recoveryStore: root.appendingPathComponent("recovery.json"),
            isolatedCredentials: Credentials(account: "manual-context-fixture-account", password: "manual-context-fixture-password"),
            memoryStore: root.appendingPathComponent("network-memory.json"),
            runAutomaticLoopInIsolation: waiter != nil,
            loopSleep: sleep,
            recordStoreDirectory: root,
            networkInformationReader: { await path(false) },
            manualNetworkReader: { try await reader.read() }, credentialDeletion: {})
        model.setProbeMode(.complete); model.setMonitoringMode(.recover)
        model.applyEnvironmentObservation(path(false, constrained: constrained))
        return model
    }
    /// Capture real tracked task handles only for deterministic waiting. No production
    /// test API or guessed scheduling delay is needed to drain a cancelled reader.
    private static func tasks(_ model: AppModel) -> [Task<Void, Never>] {
        guard let value = Mirror(reflecting: model).children.first(where: { $0.label == "backgroundTasks" })?.value
            as? [UUID: Task<Void, Never>] else { fatalError("Tracked task fixture contract changed") }
        return Array(value.values)
    }
    private static func finish(_ captured: [Task<Void, Never>]) async { for task in captured { await task.value } }
    private static func finishCurrent(_ model: AppModel) async { await finish(tasks(model)) }
    private static func completeRead(_ model: AppModel, reader: ManualContextReader, id: Int, result: PathObservation) async {
        await reader.waitForCall(id)
        let capture = tasks(model)
        await reader.complete(id, with: result)
        await finish(capture)
        await finishCurrent(model)
    }
    private static func primeOnline(_ model: AppModel, reader: ManualContextReader) async -> AppModel.ForcedLoginConfirmation {
        model.connect()
        await completeRead(model, reader: reader, id: 1, result: path(false))
        guard let confirmation = model.forcedLoginConfirmation() else { fatalError("No fixture forced-login confirmation") }
        return confirmation
    }

    private enum PanelStop { case snapshot, probe }
    private static func checkPanelSchedule(changed: Bool, cancel: Bool = false,
                                           stop: PanelStop? = nil, elapsed: Int = 61) async throws {
        let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
        let reader = ManualContextReader(), service = ManualContextService(), waiter = ManualContextWaiter()
        let clock = ManualContextClock()
        var memory = NetworkMemory(salt: "00112233445566778899aabbccddeeff")
        for wired in [false, true] {
            guard let descriptor = route(wired).descriptor,
                  memory.remember(descriptor, area: "teaching", proofTeaching: true, proofDormitory: false,
                                  now: clock.date.addingTimeInterval(-1_200), newID: wired ? "b194abcd" : "a193abcd") != nil
            else { fatalError("Missing remembered route fixture") }
        }
        try NetworkMemoryFile.write(memory.encoded(), to: root.appendingPathComponent("network-memory.json"))
        let model = fixture(root, reader: reader, service: service, clock: clock, waiter: waiter, constrained: true)
        for id in 1...2 {
            await waiter.waitForCall(id)
            clock.advance(TimeInterval((await waiter.delays())[id - 1]))
            await waiter.release(id)
        }
        await waiter.waitForCall(3)
        let original = model.nextCheckAt
        check(original == clock.date.addingTimeInterval(120) && model.networkRemembered,
              "Remembered constrained Wi-Fi reaches the 120-second monitoring interval")
        let previous = await service.snapshot()
        clock.advance(TimeInterval(elapsed))
        await service.setOnline(false, interface: "en12")
        check(model.refreshOnPanelOpen(), "A stale panel can request a local attachment snapshot")
        await reader.waitForCall(1)
        let capture = tasks(model)
        if let stop {
            switch stop {
            case .snapshot:
                model.stopPanelCheck()
                await reader.complete(1, with: path(true))
            case .probe:
                await service.pause(.probe)
                await reader.complete(1, with: path(false, constrained: true))
                await service.waitForPhase(.probe)
                let probing = tasks(model)
                model.stopPanelCheck()
                await service.release(.probe)
                await finish(probing)
            }
            await finish(capture)
            await waiter.waitForCall(4)
            let latest = await service.snapshot()
            check((await waiter.delays()).last == 120 - elapsed && model.nextCheckAt == original,
                  "Stopping an on-open refresh keeps the original deadline at either stage")
            check(model.isOnline && !model.usingWiredCampusRoute && latest.submissions.isEmpty,
                  "Late cancelled panel work cannot replace the monitored path or submit")
            check(await model.prepareForAppMaintenance(), "Stopped panel leaves a cancellable loop")
            return
        }
        if cancel { model.cancelPendingManualNetworkRead() }
        await reader.complete(1, with: path(changed, constrained: !changed))
        await finish(capture)
        await waiter.waitForCall(4)
        let resumed = await service.snapshot()
        if cancel || !changed {
            check((await waiter.delays()).last == 59 && model.nextCheckAt == original,
                  "The original deadline survives an unchanged or dismissed panel snapshot")
            let expected = cancel ? previous.probes : previous.probes + [route(false)]
            check(resumed.probes == expected && resumed.submissions.isEmpty && model.isOnline,
                  "Only an accepted same-path snapshot can run one panel probe")
        } else {
            check((await waiter.delays()).last == 0 && model.nextCheckAt == clock.date && model.networkRemembered,
                  "A newly observed remembered Ethernet attachment takes immediate priority over the Wi-Fi deadline")
            check(resumed.probes == previous.probes && resumed.submissions.isEmpty,
                  "The panel yields the new path to monitoring without a duplicate manual probe")
            await waiter.release(4)
            await waiter.waitForCall(5)
            let first = await service.snapshot()
            check((await waiter.delays()).last == 1 && first.probes == previous.probes + [route(true)]
                  && first.submissions.isEmpty && model.engineStatus == "confirming",
                  "The first wired failure schedules confirmation in one second without submitting")
            clock.advance(1)
            await waiter.release(5)
            await waiter.waitForCall(6)
            let recovered = await service.snapshot()
            check(recovered.submissions == [route(true)] && model.isOnline,
                  "The second wired failure permits one bound login and a successful recheck")
        }
        check(await model.prepareForAppMaintenance(), "Panel handoff leaves a cancellable monitoring loop")
    }

    static func main() async throws {
        setbuf(stdout, nil)
        alarm(60) // Deadlock guard only; no timing assertion or scheduler sleep.
        defer { alarm(0) }

        do {
            let clock = ManualContextClock(), reader = ManualContextReader()
            let model = AppModel(client: ManualContextService(), isolated: true, now: { clock.date },
                monotonicNow: { clock.monotonic }, backgroundNetworkReader: { try await reader.read() })
            check(model.remainingEnvironmentInterval == 0, "No presentation read can delay initial detection")
            model.setForeground(true); await reader.waitForCall(1)
            let work = tasks(model)
            await reader.complete(1, with: path(false)); await finish(work)
            check(model.remainingEnvironmentInterval == 5, "A fresh foreground snapshot replaces an overlapping periodic read")
            clock.advance(3.25)
            check(model.remainingEnvironmentInterval == 1.75, "Deferral ends at the original five-second boundary")
            clock.advance(1.75)
            check(model.remainingEnvironmentInterval == 0, "A stale local snapshot cannot suppress the next poll")
            model.setSleeping(true)
            check(model.scheduledCheckTime == nil, "Sleep does not advertise an unavailable check")
        }

        // A stopped probe has no completed result. Its admission alone must still
        // prevent a burst of checks when the panel is repeatedly reopened.
        do {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let clock = ManualContextClock(), reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service, clock: clock)
            model.setMonitoringMode(.manual)
            await service.pause(.probe)
            check(model.refreshOnPanelOpen(), "An idle panel starts its first check")
            await reader.waitForCall(1)
            await reader.complete(1, with: path(false))
            await service.waitForPhase(.probe)
            let running = tasks(model)
            model.cancelPendingManualNetworkRead()
            check(model.busy && !model.refreshOnPanelOpen(), "Closing the panel leaves an admitted probe running")
            model.stopPanelCheck()
            await service.release(.probe)
            await finish(running)
            clock.advance(59)
            check(!model.busy && model.lastCheckedAt == nil && !model.refreshOnPanelOpen(),
                  "A stopped panel probe with no result is still throttled before sixty seconds")
            clock.advance(1)
            check(model.refreshOnPanelOpen(), "The admission throttle expires at sixty seconds")
            await completeRead(model, reader: reader, id: 2, result: path(false))
            let state = await service.snapshot()
            check(model.isOnline && state.probes == [route(false), route(false)] && state.submissions.isEmpty,
                  "Only the stopped probe and the newly eligible check run, without login")
        }

        // An interrupted local read has not sent a probe. A fresh panel should
        // immediately retry even when the old reader ignores cancellation.
        for interruption in ["failure", "close", "samePath"] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let clock = ManualContextClock(), reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service, clock: clock)
            model.setMonitoringMode(.manual)
            check(model.refreshOnPanelOpen(), "\(interruption): opening starts a local path read")
            await reader.waitForCall(1)
            let pending = tasks(model)
            check(!model.refreshOnPanelOpen(), "\(interruption): concurrent opens share the pending read")
            switch interruption {
            case "failure":
                await reader.fail(1)
                await finish(pending)
                check(model.manualNetworkReadError == SharedCopy.t("env.refreshFailed"),
                      "A failed panel read reports the capture error")
            case "close": model.cancelPendingManualNetworkRead()
            case "samePath": model.applyEnvironmentObservation(path(false))
            default: fatalError()
            }
            let before = await service.snapshot()
            check(!model.busy && model.lastCheckedAt == nil && model.nextCheckAt == nil
                  && before.probes.isEmpty && before.submissions.isEmpty,
                  "\(interruption): interruption leaves no probe, result or automatic retry")
            check(model.refreshOnPanelOpen(), "\(interruption): reopening immediately retries the unsent check")
            await reader.waitForCall(2)
            if interruption != "failure" {
                await reader.complete(1, with: path(true))
                await finish(pending)
                check(model.busy && !model.usingWiredCampusRoute && !model.refreshOnPanelOpen(),
                      "\(interruption): a late obsolete read cannot replace or release the new one")
            }
            await completeRead(model, reader: reader, id: 2, result: path(false))
            let after = await service.snapshot()
            check(model.isOnline && model.manualNetworkReadError == nil && !model.refreshOnPanelOpen()
                  && after.probes == [route(false)] && after.submissions.isEmpty,
                  "\(interruption): retry checks once without login and a further open reuses the result")
        }

        // Public checks may follow a new primary. A trust decision must only ever
        // affect the exact network that was visible when the user pressed the button.
        for remember in [false, true] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            func decide() {
                if remember { model.verifyAndRememberCurrentNetwork() }
                else { model.authorizeCurrentNetwork() }
            }
            decide()
            await reader.waitForCall(1)
            decide()
            model.checkConnection()
            await model.runAutomaticCycle()
            let calls = await reader.calls
            let heartbeat = await Task { @MainActor in model.busy && model.readingForNetworkDecision }.value
            check(model.networkDecisionPending && !model.showsConnectivityProgress,
                  "Reading the local attachment does not pretend to run public probes")
            check(calls == 1 && heartbeat && !model.currentNetworkAuthorized && !model.networkRemembered,
                  "A network decision stays responsive, coalesces clicks and cannot rely on the displayed snapshot")
            await completeRead(model, reader: reader, id: 1, result: path(true))
            let skipped = await service.snapshot()
            check(model.usingWiredCampusRoute && !model.currentNetworkAuthorized && model.rememberedNetworks.isEmpty
                  && model.manualNetworkReadError == SharedCopy.t("guard.networkChanged") && !model.busy,
                  "Reading a different primary updates the display without granting trust or saving the new network")
            check(skipped.probes.isEmpty && skipped.discoveries.isEmpty && skipped.submissions.isEmpty,
                  "A changed primary cannot receive a verification intended for its predecessor")
            decide(); await reader.waitForCall(2)
            let pending = tasks(model)
            await reader.fail(2); await finish(pending)
            check(!model.busy && !model.currentNetworkAuthorized && model.rememberedNetworks.isEmpty
                  && model.manualNetworkReadError == SharedCopy.t("env.refreshFailed"),
                  "A failed read leaves no permission, saved record or busy flag")
            decide()
            await completeRead(model, reader: reader, id: 3, result: path(true))
            let fresh = await service.snapshot()
            check(!model.busy && model.manualNetworkReadError == nil
                  && (remember ? model.networkRemembered : model.currentNetworkAuthorized)
                  && (remember || model.rememberedNetworks.isEmpty),
                  "A new explicit decision for the now-visible Ethernet route succeeds")
            check(fresh.discoveries == (remember ? [route(true)] : []) && fresh.submissions.isEmpty,
                  "Only the requested Ethernet verification uses discovery, with no credential submission")
            if remember {
                let records = model.rememberedNetworks
                model.verifyCurrentCampusService()
                await completeRead(model, reader: reader, id: 4, result: path(false))
                let completed = await service.snapshot()
                check(!model.usingWiredCampusRoute && model.rememberedNetworks == records
                      && completed.discoveries == fresh.discoveries && completed.submissions.isEmpty,
                      "A service-only check also stops at handoff and preserves existing records")
            }
        }

        for remember in [false, true] {
            for interruption in ["close", "cancel", "sleep", "revoke", "forget", "samePath", "changeArea"] {
                let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
                let reader = ManualContextReader(), service = ManualContextService()
                let model = fixture(root, reader: reader, service: service)
                if remember { model.verifyAndRememberCurrentNetwork() } else { model.authorizeCurrentNetwork() }
                await reader.waitForCall(1)
                let captured = tasks(model)
                switch interruption {
                case "close": model.cancelPendingManualNetworkRead()
                case "cancel": model.cancelCurrentOperation()
                case "sleep": model.setSleeping(true)
                case "revoke": model.revokeCurrentNetworkAuthorization()
                case "forget": model.forgetAllNetworks()
                case "samePath": model.applyEnvironmentObservation(path(false))
                case "changeArea": model.area = .teaching
                default: fatalError()
                }
                check(!model.busy && !model.readingForNetworkDecision,
                      "\(interruption) releases the local network decision immediately")
                await reader.complete(1, with: path(false)); await finish(captured); await finishCurrent(model)
                let state = await service.snapshot()
                check(!model.currentNetworkAuthorized && model.rememberedNetworks.isEmpty && !model.busy
                      && state.probes.isEmpty && state.discoveries.isEmpty && state.submissions.isEmpty,
                      "\(interruption) prevents stale local metadata from authorizing or probing a network")
            }
        }

        do {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            _ = await primeOnline(model, reader: reader)
            model.checkConnection(); await reader.waitForCall(2)
            let captured = tasks(model)
            var heartbeat = false
            await Task { @MainActor in heartbeat = true }.value
            model.checkConnection(); model.connect(); await model.runAutomaticCycle()
            let before = await service.snapshot()
            let reads = await reader.calls
            check(heartbeat && model.busy && reads == 2 && before.probes == [route(false)] && before.submissions.isEmpty,
                  "A suspended worker capture keeps the main actor responsive, coalesces repeated clicks and blocks automatic admission")
            await reader.complete(2, with: path(true)); await finish(captured); await finishCurrent(model)
            let after = await service.snapshot()
            check(model.usingWiredCampusRoute && after.probes == [route(false), route(true)] && after.submissions.isEmpty
                  && !model.networkRemembered && !model.currentNetworkAuthorized,
                  "A fresh unknown Ethernet observation is fully applied before a manual detection probes its own source and DNS")
        }

        do {
            let reader = ManualContextReader(), metadata = ManualContextReader(), service = ManualContextService()
            let clock = ManualContextClock()
            let model = AppModel(client: service, isolated: true, monotonicNow: { clock.monotonic },
                backgroundNetworkReader: { try await metadata.read() },
                manualNetworkReader: { try await reader.read() })
            model.applyEnvironmentObservation(path(false))
            for _ in 0..<10 { model.setForeground(true) }
            await metadata.waitForCall(1)
            let older = tasks(model)
            check(older.count == 1, "Concurrent activation callbacks request only one metadata read")
            model.checkConnection()
            await reader.waitForCall(1)
            model.setForeground(true)
            await metadata.complete(1, with: path(true))
            await finish(older)
            check(model.busy && !model.usingWiredCampusRoute,
                  "A late metadata poll cannot replace or cancel an in-flight manual acquisition")
            await completeRead(model, reader: reader, id: 1, result: path(false))
            let result = await service.snapshot()
            check(result.probes == [route(false)] && result.submissions.isEmpty && !model.busy,
                  "Manual detection finishes once on its freshly observed interface")
            model.setForeground(true)
            check(tasks(model).isEmpty, "Reopening immediately after a fresh capture skips only the presentation read")
            clock.advance(2)
            model.setForeground(true); await metadata.waitForCall(2)
            let pending = tasks(model)
            model.setSleeping(true)
            await metadata.complete(2, with: path(true)); await finish(pending)
            check(!model.usingWiredCampusRoute && !model.networkAvailable,
                  "Metadata returning across sleep cannot revive a stale interface")
        }
        do {
            let metadata = ManualContextReader(), service = ManualContextService()
            let model = AppModel(client: service, isolated: true, backgroundNetworkReader: { try await metadata.read() })
            model.applyEnvironmentObservation(path(false)); model.setMonitoringMode(.observe)
            let cycle = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(1)
            await metadata.fail(1); await cycle.value
            check((await service.snapshot()).probes.isEmpty, "A failed capture cannot let automatic work borrow an old route")
            let next = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(2)
            await metadata.complete(2, with: path(false)); await next.value
            check((await service.snapshot()).probes == [route(false)], "The next round captures and probes normally")
        }

        do {
            let waiter = ManualContextWaiter(), metadata = ManualContextReader(), service = ManualContextService()
            let clock = ManualContextClock()
            let model = AppModel(client: service, isolated: true, now: { clock.date }, monotonicNow: { clock.monotonic },
                isolatedCredentials: Credentials(account: "manual-context-fixture-account", password: "manual-context-fixture-password"),
                runAutomaticLoopInIsolation: true, loopSleep: { try await waiter.sleep($0) },
                backgroundNetworkReader: { try await metadata.read() })
            model.applyEnvironmentObservation(path(false))
            model.applyEnvironmentObservation(path(true))
            model.setMonitoringMode(.recover)
            await waiter.waitForCall(1)
            check(await waiter.delays() == [0], "A new attachment starts immediately")
            for id in 1...3 {
                await waiter.release(id); await metadata.waitForCall(id)
                await metadata.fail(id)
                await waiter.waitForCall(id + 1)
                let delay = (await waiter.delays())[id]
                check(delay > 0, "Failed background capture under a priority deadline cannot form a zero-wait loop")
                check((await service.snapshot()).probes.isEmpty, "A blocked recovery still requires fresh local evidence")
                clock.advance(TimeInterval(delay))
            }
            await waiter.release(4); await metadata.waitForCall(4); await metadata.complete(4, with: path(true))
            await waiter.waitForCall(5)
            let state = await service.snapshot()
            check(state.probes == [route(true)] && state.submissions.isEmpty,
                  "A fresh capture ends the blocked interval with exactly one check on the new primary")
            check(await model.prepareForAppMaintenance(), "An idle monitoring timer remains cancellable")
        }

        do {
            let metadata = ManualContextReader(), reader = ManualContextReader(), service = ManualContextService()
            let model = AppModel(client: service, isolated: true, backgroundNetworkReader: { try await metadata.read() },
                manualNetworkReader: { try await reader.read() })
            model.applyEnvironmentObservation(path(false))
            model.setMonitoringMode(.observe)
            let cycle = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(1)
            model.setForeground(true)
            check(!model.refreshOnPanelOpen() && model.canStartManualCheck,
                  "Opening the panel yields to automatic capture while an explicit check remains available")
            model.checkConnection()
            await reader.waitForCall(1)
            await metadata.complete(1, with: path(true))
            await cycle.value
            check((await service.snapshot()).probes.isEmpty && model.busy && !model.usingWiredCampusRoute,
                  "An explicit check owns the pending read and rejects a late automatic route")
            await completeRead(model, reader: reader, id: 1, result: path(false))
            let result = await service.snapshot()
            check(model.isOnline && result.probes == [route(false)] && result.submissions.isEmpty,
                  "An explicit check finishes on its own fresh route without an automatic duplicate")
            let stale = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(2)
            model.setProbeMode(.complete)
            model.setProbeMode(.quick)
            await metadata.complete(2, with: path(true))
            await stale.value
            check((await service.snapshot()).probes == result.probes && !model.usingWiredCampusRoute,
                  "A round trip through the probe setting still supersedes a pending automatic read")
        }

        // Panel dismissal invalidates old confirmations, but is not a request to
        // cancel the monitoring loop while it is acquiring its own local proof.
        do {
            let waiter = ManualContextWaiter(), metadata = ManualContextReader(), service = ManualContextService()
            let clock = ManualContextClock()
            let model = AppModel(client: service, isolated: true, now: { clock.date }, monotonicNow: { clock.monotonic },
                isolatedCredentials: Credentials(account: "manual-context-fixture-account", password: "manual-context-fixture-password"),
                runAutomaticLoopInIsolation: true, loopSleep: { try await waiter.sleep($0) },
                backgroundNetworkReader: { try await metadata.read() })
            model.applyEnvironmentObservation(path(false))
            model.authorizeCurrentNetwork()
            await service.setOnline(false)
            model.setMonitoringMode(.recover)
            for id in 1...2 {
                await waiter.waitForCall(id)
                clock.advance(TimeInterval((await waiter.delays())[id - 1]))
                await waiter.release(id)
                await metadata.waitForCall(id)
                model.cancelPendingManualNetworkRead()
                await metadata.complete(id, with: path(false))
                await waiter.waitForCall(id + 1)
                let state = await service.snapshot()
                if id == 1 {
                    check(state.probes == [route(false)] && state.submissions.isEmpty && model.engineStatus == "confirming",
                          "Closing during the first automatic capture still probes once and waits for confirmation")
                } else {
                    check(state.probes == [route(false), route(false), route(false)] && state.discoveries == [route(false)]
                          && state.submissions == [route(false)] && model.isOnline && !model.busy && model.nextCheckAt != nil,
                          "Closing during the second capture preserves one bound recovery, its verification and the next timer")
                }
            }
            check(await model.prepareForAppMaintenance(), "Panel dismissal leaves the real monitoring loop cancellable")
        }

        // A delayed local poll must not replace newer evidence used to decide
        // whether another Wi-Fi should be sought. Leave names and TUN unchanged.
        do {
            let metadata = ManualContextReader(), refresh = ManualContextReader(), service = ManualContextService()
            let model = AppModel(client: service, isolated: true,
                networkInformationReader: { try await refresh.read() },
                backgroundNetworkReader: { try await metadata.read() })
            var continuity = NetworkContinuitySnapshot(identity: nil, linkActive: false)
            continuity.tunnel = true
            continuity.requiresPhysicalBinding = true
            let virtual = PathObservation(usable: true, interfaces: "fixture", constrained: false, continuity: continuity)
            var attached = virtual
            attached.hasSatisfiedPhysicalPath = true
            model.setMonitoringMode(.observe)
            model.applyEnvironmentObservation(attached)
            let stale = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(1)
            model.refreshDisplayedNetwork()
            await completeRead(model, reader: refresh, id: 1, result: virtual)
            check(!model.wifiRecovery.hasExistingConnection, "An explicit refresh drops old physical evidence on a pure TUN")
            await metadata.complete(1, with: attached)
            await stale.value
            check(!model.wifiRecovery.hasExistingConnection, "A late poll cannot restore the previous Wi-Fi search block")
            for (index, next) in [attached, virtual].enumerated() {
                let cycle = Task { await model.runAutomaticCycle() }
                await metadata.waitForCall(index + 2)
                await metadata.complete(index + 2, with: next)
                await cycle.value
                check(model.wifiRecovery.hasExistingConnection == next.hasSatisfiedPhysicalPath && !model.currentNetworkAuthorized,
                      "A fresh poll updates only the physical search block even when the TUN and label stay unchanged")
            }
            model.applyEnvironmentObservation(attached)
            let preSleep = Task { await model.runAutomaticCycle() }
            await metadata.waitForCall(4)
            model.setSleeping(true)
            model.setSleeping(false)
            await metadata.waitForCall(5)
            await metadata.complete(5, with: virtual)
            await finishCurrent(model)
            check(!model.wifiRecovery.hasExistingConnection, "The wake capture drops the pre-sleep physical path")
            await metadata.complete(4, with: attached)
            await preSleep.value
            check(!model.wifiRecovery.hasExistingConnection, "A delayed pre-sleep read cannot block a post-wake search")
            let result = await service.snapshot()
            check(result.probes.isEmpty && result.discoveries.isEmpty && result.submissions.isEmpty,
                  "Physical path evidence alone cannot authorize a bound probe or campus login")
        }

        for first in ["trust", "probe", "cancelTrust"] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            await service.pause(.probe)
            let cycle = Task { await model.runAutomaticCycle() }
            await service.waitForPhase(.probe)
            check(model.busy && model.canStartManualCheck, "The read-only automatic probe may yield to an explicit check")
            model.authorizeCurrentNetwork(); await reader.waitForCall(1)
            let pending = tasks(model)
            check(!model.canStartManualCheck, "Trust and another manual request cannot claim the same snapshot")
            if first == "cancelTrust" { model.cancelCurrentOperation() }
            if first == "probe" {
                await service.release(.probe); await cycle.value
                check(model.busy && model.readingForNetworkDecision && !model.currentNetworkAuthorized,
                      "Finishing a probe cannot clear the busy state of a pending trust decision")
            }
            await reader.complete(1, with: path(false)); await finish(pending)
            if first != "probe" {
                check(model.busy && !model.readingForNetworkDecision, "A trust decision does not interrupt an existing probe")
                await service.release(.probe); await cycle.value
            }
            let snapshot = await service.snapshot()
            check(!model.busy && model.isOnline && model.currentNetworkAuthorized == (first != "cancelTrust")
                  && snapshot.probes == [route(false)] && snapshot.submissions.isEmpty,
                  "\(first): probe result, explicit permission, and cancellation keep independent ownership")
        }

        do {
            let metadata = ManualContextReader(), service = ManualContextService()
            let model = AppModel(client: service, isolated: true, backgroundNetworkReader: { try await metadata.read() })
            model.applyEnvironmentObservation(path(false))
            model.setSleeping(true); model.setSleeping(false)
            await metadata.waitForCall(1)
            let first = tasks(model)
            check(!model.networkAvailable && !model.canTrustCurrentNetwork,
                  "Wake returns before the worker read and cannot use the pre-sleep network")
            model.setSleeping(true); model.setSleeping(false)
            await metadata.waitForCall(2)
            await metadata.complete(1, with: path(false)); await finish(first)
            check(!model.networkAvailable, "An older wake cannot restore Wi-Fi across another suspension")
            model.cancelPendingManualNetworkRead()
            await metadata.complete(2, with: path(true)); await finishCurrent(model)
            check(model.usingWiredCampusRoute && model.networkAvailable && !model.currentNetworkAuthorized,
                  "Closing during wake preserves the new primary without restoring trust")
            check((await service.snapshot()).probes.isEmpty, "A manual-mode wake reads metadata only")
        }

        for interruption in ["cancel", "samePathNotification", "changedPath", "refresh", "identificationRefresh", "sleep", "close", "mode", "area", "accountDeletion"] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            model.connect(); await reader.waitForCall(1)
            let captured = tasks(model)
            switch interruption {
            case "cancel": model.cancelCurrentOperation()
            case "samePathNotification": model.applyEnvironmentObservation(path(false))
            case "changedPath": model.applyEnvironmentObservation(path(true))
            case "refresh": model.refreshDisplayedNetwork()
            case "identificationRefresh": model.refreshPhysicalIdentification()
            case "sleep": model.setSleeping(true)
            case "close": model.cancelPendingManualNetworkRead()
            case "mode": model.setMonitoringMode(.manual)
            case "area": model.area = .dormitory
            case "accountDeletion": await model.deleteSavedCredentials()
            default: fatalError("Unknown fixture interruption")
            }
            check(!model.busy, "\(interruption): pending capture ownership is revoked immediately")
            await reader.complete(1, with: path(false)); await finish(captured); await finishCurrent(model)
            let snapshot = await service.snapshot()
            check(snapshot.probes.isEmpty && snapshot.discoveries.isEmpty && snapshot.submissions.isEmpty && !model.busy,
                  "\(interruption): deliberately late capture cannot start detection, discovery or credentials")
            if interruption == "changedPath" {
                check(model.usingWiredCampusRoute, "A late Wi-Fi capture cannot replace the newer physical Ethernet context")
            }
        }

        do {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            _ = await primeOnline(model, reader: reader)
            let original = await service.snapshot()
            model.errorMessage = "Fixture unrelated storage error"
            model.connect(); await reader.waitForCall(2)
            let captured = tasks(model)
            await reader.fail(2); await finish(captured)
            let failure = await service.snapshot()
            check(model.manualNetworkReadError == SharedCopy.t("env.refreshFailed") && !model.busy
                  && failure.probes == original.probes && failure.submissions.isEmpty,
                  "A failed fresh capture is visible and never falls back to the previously online Wi-Fi")
            check(model.errorMessage == "Fixture unrelated storage error", "Capture failure preserves an unrelated storage error")
            model.checkConnection()
            await completeRead(model, reader: reader, id: 3, result: path(false))
            check(model.manualNetworkReadError == nil && model.errorMessage == "Fixture unrelated storage error"
                  && model.lastInternetCheck?.base.allPassed == true,
                  "Successful capture recovery clears only its own error and resumes the ordinary detection flow")
        }

        for change in ["result", "probeMode", "probeModeRoundTrip", "websiteStrategy", "area", "mode", "modeRoundTrip", "route", "close"] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            let confirmation = await primeOnline(model, reader: reader)
            check(model.canContinueForcedLogin(confirmation), "\(change): confirmation is captured while its displayed result is current")
            switch change {
            case "result":
                model.checkConnection()
                await completeRead(model, reader: reader, id: 2, result: path(false))
            case "probeMode": model.setProbeMode(.quick)
            case "probeModeRoundTrip": model.setProbeMode(.quick); model.setProbeMode(.complete)
            case "websiteStrategy": model.setWebsiteStrategy(.direct)
            case "area": model.area = .dormitory
            case "mode": model.setMonitoringMode(.observe)
            case "modeRoundTrip": model.setMonitoringMode(.manual); model.setMonitoringMode(.recover)
            case "route": model.applyEnvironmentObservation(path(true))
            case "close": model.cancelPendingManualNetworkRead()
            default: fatalError("Unknown confirmation change")
            }
            let before = await reader.calls
            check(!model.canContinueForcedLogin(confirmation), "\(change): a displayed confirmation expires when its bound context changes")
            model.connectEvenIfOnline(confirmation: confirmation)
            model.connectEvenIfOnline(confirmation: nil)
            let snapshot = await service.snapshot()
            check(await reader.calls == before && snapshot.submissions.isEmpty,
                  "\(change): stale or default-cancel confirmation cannot acquire a new snapshot or submit credentials")
        }

        for force in [true, false] {
            for age: TimeInterval in [299.875, 300] {
                let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
                let reader = ManualContextReader(), service = ManualContextService(), clock = ManualContextClock()
                let model = fixture(root, reader: reader, service: service, clock: clock)
                if force { model.connect() }
                else { await service.setPartial(); model.checkConnection() }
                await completeRead(model, reader: reader, id: 1, result: path(false))
                guard let stamp = model.lastCheckedAt else { fatalError("Missing completed check") }
                // Anchor the virtual clock to the worker's original completion stamp.
                clock.date = stamp.addingTimeInterval(299)
                let action = force ? "Forced" : "Partial"
                let context = force ? model.forcedLoginConfirmation() : model.partialLoginConfirmation()
                guard let context else { fatalError("Missing \(action) confirmation at 299 seconds") }
                let before = await service.snapshot()
                if force { model.connectEvenIfOnline(confirmation: context) }
                else { model.connectAfterPartialCheck(context) }
                await reader.waitForCall(2)
                clock.advance(age - 299)
                await completeRead(model, reader: reader, id: 2, result: path(false))
                let after = await service.snapshot()
                if age < 300 {
                    check(after.submissions == [route(false)] && !model.busy,
                          "\(action) confirmation still admits one submission just before expiry")
                    continue
                }
                check(after.probes == before.probes && after.discoveries == before.discoveries
                      && after.submissions.isEmpty && !model.busy,
                      "\(action) confirmation expires while the same path is being captured at 300 seconds")
                for invalidAge: TimeInterval in [300, -1, .infinity] {
                    clock.date = stamp.addingTimeInterval(invalidAge)
                    let replacement = force ? model.forcedLoginConfirmation() : model.partialLoginConfirmation()
                    if force { model.connectEvenIfOnline(confirmation: context) }
                    else { model.connectAfterPartialCheck(context) }
                    check(await reader.calls == 2 && replacement == nil && !model.busy,
                          "\(action) evidence aged \(invalidAge) cannot offer or resume a confirmation")
                }
            }
        }

        for duringCapture in ["newObservation", "routeNotification", "close"] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            let confirmation = await primeOnline(model, reader: reader)
            let before = await service.snapshot()
            model.connectEvenIfOnline(confirmation: confirmation); await reader.waitForCall(2)
            let captured = tasks(model)
            if duringCapture == "routeNotification" { model.applyEnvironmentObservation(path(true)) }
            if duringCapture == "close" { model.cancelPendingManualNetworkRead() }
            await reader.complete(2, with: duringCapture == "newObservation" ? path(true) : path(false))
            await finish(captured); await finishCurrent(model)
            let after = await service.snapshot()
            check(after.probes.count == before.probes.count && after.submissions.isEmpty && !model.busy,
                  "\(duringCapture): a confirmation cannot be transferred across capture application or cancellation into an admitted force login")
            if duringCapture != "close" { check(model.usingWiredCampusRoute, "\(duringCapture): the current Ethernet context survives stale confirmation") }
        }

        do {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            let confirmation = await primeOnline(model, reader: reader)
            model.connectEvenIfOnline(confirmation: confirmation)
            await completeRead(model, reader: reader, id: 2, result: path(false))
            let snapshot = await service.snapshot()
            check(snapshot.submissions == [route(false)] && snapshot.discoveries == [route(false)] && model.isOnline,
                  "An unchanged explicit confirmation admits exactly one fake teaching submission and same-binding confirmation")
            model.connectEvenIfOnline(confirmation: confirmation)
            let reads = await reader.calls, replay = await service.snapshot()
            check(reads == 2 && replay.submissions.count == 1,
                  "A consumed confirmation cannot be replayed for another capture or submission")
        }

        for phase in [ManualContextService.Phase.preflight, .submission, .confirmation] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService()
            let model = fixture(root, reader: reader, service: service)
            let confirmation = await primeOnline(model, reader: reader)
            await service.setOnline(false); await service.pause(phase)
            model.connect(); await reader.waitForCall(2)
            let capture = tasks(model)
            await reader.complete(2, with: path(false)); await finish(capture)
            await service.waitForPhase(phase)
            let operation = tasks(model)
            model.checkConnection(); model.connect(); model.connectEvenIfOnline(confirmation: confirmation)
            let reads = await reader.calls, competing = await service.snapshot()
            check(model.busy && reads == 2 && competing.submissions.count == (phase == .preflight ? 0 : 1),
                  "\(phase): competing detection, login and force clicks cannot begin a new capture or preempt the credential owner")
            check(competing.probes.allSatisfy { $0 == route(false) }
                  && competing.discoveries.allSatisfy { $0 == route(false) }
                  && competing.submissions.allSatisfy { $0 == route(false) },
                  "\(phase): all observed credential-operation stages retain their original physical source and DNS")
            await service.release(phase); await finish(operation)
            let completed = await service.snapshot()
            check(model.isOnline && completed.submissions == [route(false)],
                  "\(phase): the original credential operation finishes with exactly one submission and a same-binding confirmation")
        }

        for step in [PanelStop.snapshot, .probe] {
            for elapsed in [61, 100] {
                try await checkPanelSchedule(changed: false, stop: step, elapsed: elapsed)
            }
        }
        try await checkPanelSchedule(changed: false)
        try await checkPanelSchedule(changed: true, cancel: true)
        try await checkPanelSchedule(changed: true)

        for closePanel in [false, true] {
            let root = try folder(); defer { try? FileManager.default.removeItem(at: root) }
            let reader = ManualContextReader(), service = ManualContextService(), waiter = ManualContextWaiter()
            let clock = ManualContextClock()
            let model = fixture(root, reader: reader, service: service, clock: clock, waiter: waiter)
            for id in 1...3 {
                await waiter.waitForCall(id)
                let delay = (await waiter.delays())[id - 1]
                clock.advance(TimeInterval(delay)); await waiter.release(id)
            }
            await waiter.waitForCall(4)
            let original = model.nextCheckAt
            check((await waiter.delays()).last == 60 && original == clock.date.addingTimeInterval(60),
                  "A virtual healthy monitoring sequence establishes its ordinary sixty-second deadline")
            let displayed = model.scheduledCheckTime
            check(displayed != nil, "The tray can display a scheduled time without a countdown timer")
            clock.date.addTimeInterval(3_600)
            check(model.scheduledCheckTime != displayed && model.nextCheckAt == original,
                  "Wall clock changes affect the displayed time but cannot move the schedule")
            if closePanel { clock.advance(50) }
            model.connect(); await reader.waitForCall(1)
            let capture = tasks(model)
            check(model.scheduledCheckTime == nil, "An interrupted schedule cannot display its old time")
            clock.date.addTimeInterval(-3_600)
            if closePanel { model.cancelPendingManualNetworkRead() }
            else { model.cancelCurrentOperation() }
            await waiter.waitForCall(5)
            check((await waiter.delays()).last == (closePanel ? 10 : 60) && model.nextCheckAt == original && !model.busy,
                  closePanel ? "Closing a pending manual capture restores the remaining ten seconds of the monitoring plan"
                  : "Cancelling a pending manual capture preserves an existing sixty-second plan rather than advancing it to thirty seconds")
            await reader.complete(1, with: path(false)); await finish(capture)
            check((await service.snapshot()).submissions.isEmpty, "A late cancelled capture cannot authenticate while ordinary monitoring is resumed")
            check(await model.prepareForAppMaintenance(), "The fake monitoring waiter remains cancellable and drains without real time sleeps")
        }
        print("Manual network context AppModel tests: \(assertions) assertions passed; gated fake captures, services and virtual monitoring only")
    }
}
