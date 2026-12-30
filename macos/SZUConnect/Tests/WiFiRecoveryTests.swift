#if os(macOS)
import Foundation
import CoreWLAN

private final class FakeRadio: WiFiRecoveryRadio, @unchecked Sendable {
    var permitted = true
    var connection: WiFiPhysicalState = .disconnected
    var powered: Bool? = true
    var results: [WiFiScanCandidate] = []
    var cachedResults: [WiFiScanCandidate] = []
    var cacheReads = 0
    var discarded = 0
    var cachedRequest: [String] = []
    var cachedObservationOnly: Set<Data> = []
    var onCache: (() -> Void)?
    var scanned: [String] = []
    var scanObservationOnly: [Set<Data>] = []
    var physicalChecks = 0
    var powers = 0
    var joins = 0
    var scansOnMain = false
    var changeAfterScan: WiFiPhysicalState?
    var onScan: (() -> Void)?
    var beforeRadioChange: (() -> Void)?
    var onPower: (() -> Void)?
    var onPowerState: (() -> Void)?
    var failScan = false
    var powerError: NSError?
    var scanError: NSError?
    var scanErrors: [Data: NSError] = [:]
    var associationError: NSError?
    var scanFailures: Set<String> = []
    var associationFailures: Set<String> = []
    var associated: [String] = []
    var onAssociate: (() -> Void)?
    func permissionGranted() -> Bool { permitted }
    func physicalState() -> WiFiPhysicalState { physicalChecks += 1; return connection }
    func powerState() -> Bool? { onPowerState?(); return powered }
    func setPowerOn(validate: () throws -> Void) throws {
        beforeRadioChange?()
        try validate()
        powers += 1
        if let powerError { throw powerError }
        powered = true; onPower?()
    }
    func scan(ssid: String, observeOnly: Set<Data>) throws -> [WiFiScanCandidate] {
        scansOnMain = Thread.isMainThread
        scanned.append(ssid)
        scanObservationOnly.append(observeOnly)
        onScan?()
        if let error = scanErrors[Data(ssid.utf8)] ?? scanError { throw error }
        if let changeAfterScan { connection = changeAfterScan }
        if failScan || scanFailures.contains(ssid) { throw NSError(domain: "SSID-and-secret-must-not-escape", code: 1) }
        return results
    }
    func associateOpen(_ candidate: WiFiScanCandidate, validate: () throws -> Void) throws {
        beforeRadioChange?()
        try validate()
        joins += 1; associated.append(candidate.ssid); onAssociate?()
        if let associationError { throw associationError }
        if associationFailures.contains(candidate.ssid) { throw NSError(domain: "association-error-must-not-escape", code: 2) }
    }
    func cachedNetworks(ssids: [String], observeOnly: Set<Data>) -> [WiFiScanCandidate] {
        cachedObservationOnly = observeOnly
        cacheReads += 1; cachedRequest = ssids; onCache?()
        return cachedResults
    }
    func discardCandidates() { discarded += 1 }
}

private final class BlockingScan: @unchecked Sendable {
    private let lock = NSLock()
    private var began = false
    private let completion = DispatchSemaphore(value: 0)
    var started: Bool { lock.lock(); defer { lock.unlock() }; return began }
    func block() { lock.lock(); began = true; lock.unlock(); completion.wait() }
    func resume() { completion.signal() }
}

private actor ControlledService: WiFiRecoveryServicing {
    var requests: [WiFiRecoveryRequest] = []
    var tokens: [WiFiRecoveryAuthorization] = []
    var cancelledOnEntry: [Bool] = []
    private var pending: CheckedContinuation<WiFiRecoveryResult, Never>?
    func recover(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryResult {
        requests.append(request); tokens.append(authorization); cancelledOnEntry.append(Task.isCancelled)
        return await withCheckedContinuation { pending = $0 }
    }
    func release(_ result: WiFiRecoveryResult = .joined) { pending?.resume(returning: result); pending = nil }
    var count: Int { requests.count }
    var latestValid: Bool { tokens.last?.isValid ?? false }
    var latestRequest: WiFiRecoveryRequest? { requests.last }
    func validCalls(_ expected: Int) -> Bool { count == expected && latestValid && !cancelledOnEntry.contains(true) }
}

/// Only explicit advances move retry time; host load cannot cross a deadline.
private final class ManualClock: @unchecked Sendable {
    private let lock = NSLock()
    private var date = Date(timeIntervalSince1970: 1_800_000_000)
    func now() -> Date { lock.lock(); defer { lock.unlock() }; return date }
    func advance(_ seconds: TimeInterval) { lock.lock(); date.addTimeInterval(seconds); lock.unlock() }
    func set(_ value: Date) { lock.lock(); date = value; lock.unlock() }
}

private actor ManualRetrySleeper {
    struct Ticket: Equatable, Sendable {
        let id: UUID
        let registeredAt: Date
        let deadline: Date
    }
    private struct Pending {
        let ticket: Ticket
        let continuation: CheckedContinuation<Void, Error>
    }
    private let clock: ManualClock
    private let ignoresCancellation: Bool
    private var waiting: [Pending] = []
    private var registered: [Ticket] = []
    private var cancellations: Set<UUID> = []
    private var completed: Set<UUID> = []

    init(_ clock: ManualClock, ignoresCancellation: Bool = false) {
        self.clock = clock
        self.ignoresCancellation = ignoresCancellation
    }
    func sleep(_ seconds: TimeInterval) async throws {
        let id = UUID()
        if !ignoresCancellation { try Task.checkCancellation() }
        try await withTaskCancellationHandler {
            try await withCheckedThrowingContinuation { (continuation: CheckedContinuation<Void, Error>) in
                // Cancellation can precede insertion, including while the actor is busy.
                guard ignoresCancellation || (!Task.isCancelled && !cancellations.contains(id)) else {
                    completed.insert(id)
                    continuation.resume(throwing: CancellationError())
                    return
                }
                let date = clock.now()
                let ticket = Ticket(id: id, registeredAt: date, deadline: date.addingTimeInterval(seconds))
                registered.append(ticket)
                waiting.append(Pending(ticket: ticket, continuation: continuation))
            }
        } onCancel: {
            Task { await self.cancel(id) }
        }
        if !ignoresCancellation { try Task.checkCancellation() }
    }
    private func cancel(_ id: UUID) {
        guard !completed.contains(id) else { return }
        cancellations.insert(id)
        guard !ignoresCancellation, let index = waiting.firstIndex(where: { $0.ticket.id == id }) else { return }
        let pending = waiting.remove(at: index)
        completed.insert(id)
        pending.continuation.resume(throwing: CancellationError())
    }
    func tickets() -> [Ticket] { waiting.map(\.ticket) }
    func history() -> [Ticket] { registered }
    func cancellationRequested(_ id: UUID) -> Bool { cancellations.contains(id) }
    func cancelledAndEmpty(_ id: UUID) -> Bool { cancellations.contains(id) && waiting.isEmpty }
    @discardableResult func releaseDue() -> Int {
        let due = waiting.filter { $0.ticket.deadline <= clock.now() }
        let ids = Set(due.map { $0.ticket.id })
        waiting.removeAll { ids.contains($0.ticket.id) }
        for pending in due {
            completed.insert(pending.ticket.id)
            pending.continuation.resume()
        }
        return due.count
    }
    func cancelAll() {
        let pending = waiting
        waiting.removeAll()
        for item in pending {
            completed.insert(item.ticket.id)
            item.continuation.resume(throwing: CancellationError())
        }
    }
}

private actor ObservedRadioService: WiFiRecoveryServicing {
    private let service: CoreWLANRecoveryService
    var results: [WiFiRecoveryResult] = []
    init(_ radio: FakeRadio) { service = CoreWLANRecoveryService(radio: radio) }
    func recover(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryResult {
        let result = await service.recover(request, authorization: authorization)
        results.append(result)
        return result
    }
}

@main
struct WiFiRecoveryTests {
    @MainActor private static func checkOtherScanTargets(_ check: (Bool, String) -> Void) async {
        let durable = Date.distantFuture.timeIntervalSince1970
        let a = WiFiRecoveryNetwork(id: "a", ssid: "Fixture A", displayName: "Campus", validThrough: durable)
        let b = WiFiRecoveryNetwork(id: "b", ssid: "Fixture B", displayName: "Campus", validThrough: durable)
        let openA = WiFiScanCandidate(id: UUID(), ssid: a.ssid, signal: -60, isOpen: true)
        let openB = WiFiScanCandidate(id: UUID(), ssid: b.ssid, signal: -20, isOpen: true)
        let secureA = WiFiScanCandidate(id: UUID(), ssid: a.ssid, signal: -70, isOpen: false)
        let secureB = WiFiScanCandidate(id: UUID(), ssid: b.ssid, signal: -80, isOpen: false)
        let busy = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
        func request(_ targets: [WiFiRecoveryNetwork]) -> WiFiRecoveryRequest {
            .init(networks: targets, allowPowerOn: false)
        }
        for expires in [a, b] {
            let clock = ManualClock(), radio = FakeRadio()
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let brief = WiFiRecoveryNetwork(id: expires.id, ssid: expires.ssid, displayName: expires.displayName,
                                            validThrough: clock.now().timeIntervalSince1970 + 1)
            radio.results = [secureA]
            radio.onScan = { [weak radio] in
                if radio?.scanned.last == b.ssid { clock.advance(2) }
            }
            let targets = expires.id == a.id ? [brief, b] : [a, brief]
            let result = await service.recover(request(targets), authorization: .init())
            check(result == (expires.id == a.id ? .notFound : .systemConnectionRequired)
                  && radio.scanned == [a.ssid, b.ssid] && radio.joins == 0,
                  "Only targets still current after the final scan determine whether all require a system connection")
        }
        do {
            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            let c = WiFiRecoveryNetwork(id: "c", ssid: "Fixture C", displayName: b.displayName, validThrough: durable)
            let openC = WiFiScanCandidate(id: UUID(), ssid: c.ssid, signal: -55, isOpen: true)
            radio.results = [openB, secureB, openC]
            let attempt = await service.recoverAttempt(request([a, b, c]), authorization: .init())
            check(attempt.result == .joined && radio.scanned == [a.ssid, c.ssid] && radio.associated == [c.ssid]
                  && radio.scanObservationOnly == [[Data(b.ssid.utf8), Data(c.ssid.utf8)], [Data(a.ssid.utf8)]],
                  "A can veto B immediately, but C still requires its own directed scan")
        }
        do {
            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            let c = WiFiRecoveryNetwork(id: "c", ssid: "Fixture C", displayName: a.displayName, validThrough: durable)
            let openC = WiFiScanCandidate(id: UUID(), ssid: c.ssid, signal: -55, isOpen: true)
            radio.onScan = { [weak radio] in
                if radio?.scanned.last == b.ssid { radio?.results = [secureA] }
            }
            radio.scanErrors[Data(c.ssid.utf8)] = busy
            radio.cachedResults = [openA, openC]
            let attempt = await service.recoverAttempt(request([a, b, c]), authorization: .init())
            check(attempt.result == .joined && radio.scanned == [a.ssid, b.ssid, c.ssid] && radio.cacheReads == 1
                  && radio.cachedRequest == [b.ssid, c.ssid] && radio.associated == [c.ssid] && attempt.cachedTargets == 1,
                  "B's later veto removes an earlier empty A before the single busy-cache fallback")
        }
        for similar in ["Fixture B2", "fixture B", "Fixture B "] {
            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            radio.results = [openA, .init(id: UUID(), ssid: similar, signal: -15, isOpen: false)]
            _ = await service.recover(request([a, b]), authorization: .init())
            radio.results = [openB]
            let later = await service.recover(request([b]), authorization: .init())
            check(later == .joined && radio.associated == [a.ssid, b.ssid],
                  "Different case, prefix or trailing space cannot restrict another remembered target")
        }
        enum Change: CaseIterable { case none, cancelled, withdrawn, unselected, expired, expiresDuringRead, replaced }
        for cache in [false, true] {
            for change in Change.allCases {
                let clock = ManualClock(), radio = FakeRadio(), token = WiFiRecoveryAuthorization()
                let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
                let deadline = clock.now().timeIntervalSince1970 + (change == .expired ? -1 : 1)
                let brief = WiFiRecoveryNetwork(id: b.id, ssid: b.ssid, displayName: b.displayName, validThrough: deadline)
                let selection = change == .unselected ? [a] : [a, brief]
                let included = change != .unselected && change != .expired
                let cancel = change == .cancelled || change == .withdrawn
                let duringRead = {
                    if change == .expiresDuringRead { clock.advance(2) }
                    if cancel { token.invalidate() }
                    if change == .withdrawn { service.retainProtection(for: [a]) }
                }
                let rows = [openA, openB, secureB]
                if cache { radio.scanError = busy; radio.cachedResults = rows; radio.onCache = duringRead }
                else { radio.results = rows; radio.onScan = duringRead }
                let initial = await service.recoverAttempt(request(selection), authorization: token)
                radio.onCache = nil; radio.onScan = nil
                let expected: Set<Data> = included ? [Data(b.ssid.utf8)] : []
                check(initial.result == (cancel ? .cancelled : .joined) && radio.associated == (cancel ? [] : [a.ssid])
                      && radio.scanned == [a.ssid] && radio.scanObservationOnly == [expected]
                      && radio.cacheReads == (cache ? 1 : 0) && radio.cachedObservationOnly.isEmpty,
                      "One read can restrict B but only A may join first: \(cache), \(change)")
                radio.scanError = nil; radio.results = [openB]
                let next = change == .replaced
                    ? WiFiRecoveryNetwork(id: "replacement", ssid: b.ssid, displayName: b.displayName, validThrough: durable)
                    : b
                let later = await service.recoverAttempt(request([next]), authorization: .init())
                let blocked = change == .none || change == .cancelled
                check(later.result == (blocked ? .systemConnectionRequired : .joined)
                      && later.scans == (blocked ? 0 : 1) && later.associations == (blocked ? 0 : 1)
                      && radio.discarded == 2,
                      "Only an exact still-selected B keeps its restriction after A: \(cache), \(change)")
            }

            for failedAssociation in [false, true] {
                let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
                if failedAssociation { radio.results = [openA]; radio.associationFailures = [a.ssid] }
                else { radio.scanFailures = [a.ssid] }
                if cache { radio.scanErrors[Data(b.ssid.utf8)] = busy }
                radio.onScan = { [weak radio] in
                    guard let radio, radio.scanned.last == b.ssid else { return }
                    radio.results = [openA, secureA, openB]
                    radio.cachedResults = radio.results
                }
                let first = await service.recoverAttempt(request([a, b]), authorization: .init())
                check(first.result == .joined && radio.scanned == [a.ssid, b.ssid]
                      && radio.associated == (failedAssociation ? [a.ssid, b.ssid] : [b.ssid])
                      && radio.scanObservationOnly.last == [Data(a.ssid.utf8)]
                      && radio.cacheReads == (cache ? 1 : 0)
                      && (!cache || (radio.cachedRequest == [b.ssid] && radio.cachedObservationOnly == [Data(a.ssid.utf8)]
                                     && first.cachedTargets == 1)),
                      "A failed target stays observation-only while B remains eligible: \(cache), \(failedAssociation)")
                radio.results = [openA]; radio.onScan = nil
                radio.scanErrors = [:]; radio.scanFailures = []; radio.associationFailures = []
                let later = await service.recoverAttempt(request([a]), authorization: .init())
                check(later.result == .systemConnectionRequired && later.scans == 0 && later.associations == 0,
                      "B's snapshot can protect an earlier failed A without retrying it: \(cache), \(failedAssociation)")
            }
        }
    }

    @MainActor private static func checkAssociationGuards(_ check: (Bool, String) -> Void) async {
        let durable = Date.distantFuture.timeIntervalSince1970
        let a = WiFiRecoveryNetwork(id: "record-a", ssid: "Fixture A", displayName: "Fixture", validThrough: durable)
        let b = WiFiRecoveryNetwork(id: "record-b", ssid: "Fixture B", displayName: "Fixture", validThrough: durable)
        let open = WiFiScanCandidate(id: UUID(), ssid: a.ssid, signal: -30, isOpen: true)
        let secure = WiFiScanCandidate(id: UUID(), ssid: a.ssid, signal: -70, isOpen: false)
        let other = WiFiScanCandidate(id: UUID(), ssid: b.ssid, signal: -50, isOpen: true)
        let busy = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
        func request(_ targets: [WiFiRecoveryNetwork]) -> WiFiRecoveryRequest {
            .init(networks: targets, allowPowerOn: false)
        }
        enum Entry: CaseIterable { case power, directed, cached }
        for entry in Entry.allCases {
            for link in [WiFiPhysicalState.connected, .unknown, .disconnected] {
                let radio = FakeRadio()
                radio.powered = entry != .power
                radio.results = [open, other]
                if entry == .cached { radio.scanError = busy; radio.cachedResults = radio.results }
                radio.beforeRadioChange = { [weak radio] in radio?.connection = link }
                let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                    .init(networks: [a, b], allowPowerOn: true), authorization: .init())
                let expected: WiFiRecoveryResult = link == .connected ? .alreadyConnected :
                    link == .unknown ? .connectionUnclear : entry == .power ? .poweredOn : .joined
                let expectedFailures: [WiFiRecoveryFailure] = entry == .cached ? [.init(stage: .scan, error: busy)] : []
                check(attempt.result == expected && attempt.failures == expectedFailures && attempt.associations == radio.joins
                      && radio.powers == (expected == .poweredOn ? 1 : 0) && radio.joins == (expected == .joined ? 1 : 0),
                      "Physical state after interface lookup controls the final OS call: \(entry), \(link)")
                check(radio.physicalChecks == (entry == .power ? 2 : entry == .directed ? 3 : 4)
                      && radio.scanned == (entry == .power ? [] : [a.ssid]) && radio.cacheReads == (entry == .cached ? 1 : 0),
                      "The final gate replaces the earlier check without more queries or scans: \(entry), \(link)")
            }
        }
        for cache in [false, true] {
            for protectedFirst in [false, true] {
                let radio = FakeRadio(), rows = protectedFirst ? [secure, open] : Array(repeating: open, count: 64) + [secure]
                if cache { radio.scanError = busy; radio.cachedResults = rows + [other] }
                else { radio.results = rows + [other] }
                let service = CoreWLANRecoveryService(radio: radio)
                let attempt = await service.recoverAttempt(request([a, b]), authorization: .init())
                check(attempt.result == .joined && radio.associated == [b.ssid] && attempt.associations == 1,
                      "A protected namesake vetoes OPEN in either order without starving a separate target: \(cache), \(protectedFirst)")
                check(attempt.scans == (cache ? 1 : 2) && radio.cacheReads == (cache ? 1 : 0)
                      && attempt.cachedTargets == (cache ? 1 : 0),
                      "Only safe open targets count and no extra scan is added: \(cache), \(protectedFirst)")
                radio.results = [open]; radio.cachedResults = [open]
                let later = await service.recoverAttempt(request([a]), authorization: .init())
                check(later.result == .systemConnectionRequired && later.associations == 0 && radio.joins == 1,
                      "A later OPEN-only round cannot downgrade a mixed observation: \(cache), \(protectedFirst)")
                check(radio.discarded == 2, "Both successful and blocked attempts release native candidate handles")
            }

            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            radio.results = [secure]
            let initial = await service.recover(request([a]), authorization: .init())
            check(initial == .systemConnectionRequired && radio.joins == 0, "A protected network requires system connection")
            radio.results = [open, other]
            if cache { radio.scanError = busy; radio.cachedResults = [open, other] }
            let subsequent = await service.recoverAttempt(request([b, a]), authorization: .init())
            check(subsequent.result == .joined && radio.associated == [b.ssid] && subsequent.scans == 1
                  && (!cache || radio.cachedRequest == [b.ssid]),
                  "A protected target stays ineligible across attempts, including a busy fallback: \(cache)")
        }

        do {
            // A cached protected row can follow the first successful open candidate.
            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            radio.scanError = busy
            radio.cachedResults = [open, .init(id: UUID(), ssid: b.ssid, signal: -25, isOpen: false)]
            let first = await service.recover(request([a, b]), authorization: .init())
            radio.scanError = nil; radio.results = [other]
            let later = await service.recover(request([b]), authorization: .init())
            check(first == .joined && later == .systemConnectionRequired && radio.associated == [a.ssid],
                  "A cache snapshot protects later names before an earlier association returns")
        }
        do {
            let radio = FakeRadio(), service = CoreWLANRecoveryService(radio: radio)
            let composed = WiFiRecoveryNetwork(id: a.id, ssid: "Caf\u{e9}", displayName: a.displayName, validThrough: durable)
            let decomposed = WiFiRecoveryNetwork(id: a.id, ssid: "Cafe\u{301}", displayName: a.displayName, validThrough: durable)
            radio.results = [.init(id: UUID(), ssid: composed.ssid, signal: -10, isOpen: false),
                             .init(id: UUID(), ssid: decomposed.ssid, signal: -60, isOpen: true)]
            let first = await service.recover(request([composed]), authorization: .init())
            let later = await service.recover(request([decomposed]), authorization: .init())
            check(first == .systemConnectionRequired && later == .joined && radio.joins == 1
                  && radio.associated.first?.utf8.elementsEqual(decomposed.ssid.utf8) == true,
                  "A new byte sequence under the same record ID does not inherit another SSID's security evidence")
        }
        for cache in [false, true] {
            for fallback in [false, true] {
                let clock = ManualClock(), radio = FakeRadio()
                let due = WiFiRecoveryNetwork(id: a.id, ssid: a.ssid, displayName: a.displayName,
                                              validThrough: clock.now().timeIntervalSince1970 + 1)
                if cache { radio.scanError = busy; radio.cachedResults = [open, other] }
                else { radio.results = [open, other] }
                radio.beforeRadioChange = { clock.advance(2) }
                let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
                let attempt = await service.recoverAttempt(request(fallback ? [due, b] : [due]), authorization: .init())
                check(attempt.result == (fallback ? .joined : .noSelection)
                      && radio.associated == (fallback ? [b.ssid] : []) && attempt.associations == radio.joins
                      && radio.discarded == 1,
                      "A memory expiring during the final radio lookup cannot authorize an OS call: \(cache), \(fallback)")
            }
        }
        for cache in [false, true] {
            for protected in [false, true] {
                let radio = FakeRadio(), clock = ManualClock(), gate = BlockingScan()
                let rows = protected ? [secure] : [open]
                if cache {
                    radio.scanError = busy; radio.cachedResults = rows; radio.onCache = { gate.block() }
                } else {
                    radio.results = rows; radio.onScan = { gate.block() }
                }
                let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
                let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                    startAutomatically: false, requestsSystemPermission: false, now: { clock.now() },
                    monotonicNow: { clock.now().timeIntervalSinceReferenceDate })
                model.applyPermissionStatus(.authorized)
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [a])
                model.setAutoJoinEnabled(true)
                let pending = Task { await model.refreshOnce() }
                let timeout = ContinuousClock.now.advanced(by: .seconds(3))
                while !gate.started && ContinuousClock.now < timeout { await Task.yield() }
                check(gate.started && model.status == .searching, "A pending radio read can be cancelled: \(cache)")
                model.cancelCurrentSearch()
                gate.resume(); await pending.value
                radio.onScan = nil; radio.onCache = nil; radio.scanError = nil; radio.results = [open]
                clock.advance(29); await model.refreshOnce()
                check(model.searchCancelled && radio.scanned.count == 1 && radio.joins == 0 && radio.discarded == 1,
                      "A late result cannot join or shorten the quiet period: \(cache), \(protected)")
                clock.advance(1); await model.refreshOnce()
                check(model.status == (protected ? .systemConnectionRequired : .joined)
                      && radio.scanned.count == (protected ? 1 : 2) && radio.joins == (protected ? 0 : 1),
                      "Only the protected observation survives cancellation into the next attempt: \(cache), \(protected)")
            }
        }
        for reset in ["deselect", "forget", "expiry"] {
            let radio = FakeRadio(), clock = ManualClock()
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: false, requestsSystemPermission: false, now: { clock.now() },
                monotonicNow: { clock.now().timeIntervalSinceReferenceDate })
            let renamed = WiFiRecoveryNetwork(id: a.id, ssid: a.ssid, displayName: "Renamed",
                                              validThrough: clock.now().timeIntervalSince1970 + 300)
            func update(_ targets: [WiFiRecoveryNetwork], paused: Bool = false) {
                model.updateContext(allowRecovery: !paused, hasPhysicalConnection: false, sleeping: false,
                                    allowedNetworks: targets)
            }
            radio.results = [secure]
            model.applyPermissionStatus(.authorized)
            update([a]); model.setAutoJoinEnabled(true)
            await model.refreshOnce()
            radio.results = [open]
            clock.advance(14)
            await model.refreshOnce()
            check(model.status == .systemConnectionRequired && radio.scanned.count == 1 && radio.joins == 0,
                  "A protected first observation keeps its original retry deadline")
            clock.advance(1)
            await model.refreshOnce()
            check(model.status == .systemConnectionRequired && radio.joins == 0,
                  "The controller's next eligible round cannot downgrade the same protected network")
            update([renamed], paused: true)
            model.setAutoJoinEnabled(false); model.setAutoJoinEnabled(true)
            model.applyPermissionStatus(.denied)
            model.setPowerOnWhenDisconnected(true)
            update([renamed])
            await model.refreshOnce()
            model.applyPermissionStatus(.authorized)
            await model.refreshOnce()
            check(model.status == .systemConnectionRequired && radio.joins == 0,
                  "Rename, pause, power-only checks and permission refresh keep selected security evidence")
            switch reset {
            case "deselect":
                model.setNetworkSelected(a.id, selected: false)
                model.setNetworkSelected(a.id, selected: true)
            case "forget": update([]); update([a])
            default:
                clock.advance(301)
                await model.refreshOnce()
                check(model.selectedNetworkIDs.isEmpty, "Expired protection is released with its selection")
                update([a])
            }
            await model.refreshOnce()
            check(model.status == .joined && radio.associated == [a.ssid],
                  "A newly selected or reverified target can recover after \(reset)")
        }
    }

    @MainActor static func main() async throws {
        var passed = 0
        func check(_ value: Bool, _ title: String) {
            guard value else { fatalError("FAIL: \(title)") }
            passed += 1
            print("PASS: \(title)")
        }
        let durable = Date.distantFuture.timeIntervalSince1970
        let first = WiFiRecoveryNetwork(id: "record-a", ssid: "Campus A", displayName: "校园 A", validThrough: durable)
        let second = WiFiRecoveryNetwork(id: "record-b", ssid: "Campus B", displayName: "校园 B", validThrough: durable)
        let open = WiFiScanCandidate(id: UUID(), ssid: first.ssid, signal: -40, isOpen: true)
        let encrypted = WiFiScanCandidate(id: UUID(), ssid: first.ssid, signal: -20, isOpen: false)
        let request = WiFiRecoveryRequest(networks: [first], allowPowerOn: false)
        let directory = FileManager.default.temporaryDirectory.appendingPathComponent("szu-wifi-offline-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: directory) }

        // The real serialized service, driven exclusively by an in-memory radio.
        await checkAssociationGuards(check)
        await checkOtherScanTargets(check)
        func run(_ radio: FakeRadio, power: Bool = false, token: WiFiRecoveryAuthorization = .init(),
                 networks: [WiFiRecoveryNetwork]? = nil) async -> WiFiRecoveryResult {
            await CoreWLANRecoveryService(radio: radio).recover(.init(networks: networks ?? [first], allowPowerOn: power), authorization: token)
        }
        // Eligibility belongs to the record, not to the last path notification or scan result.
        do {
            let clock = ManualClock()
            let radio = FakeRadio()
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let controller = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: false, requestsSystemPermission: false,
                now: { clock.now() }, monotonicNow: { clock.now().timeIntervalSinceReferenceDate })
            let due = WiFiRecoveryNetwork(id: first.id, ssid: first.ssid, displayName: first.displayName,
                                          validThrough: clock.now().timeIntervalSince1970)
            controller.applyPermissionStatus(.authorized)
            controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [due])
            controller.setAutoJoinEnabled(true)
            await controller.refreshOnce()
            check(radio.scanned == [first.ssid], "Eligibility includes the last valid instant of a remembered network")
            clock.advance(5)
            radio.results = [open]
            await controller.refreshOnce()
            check(radio.scanned == [first.ssid] && radio.joins == 0 && controller.setupIssue == .noKnownNetworks,
                  "Backoff crossing expiry without path notifications prevents another scan and association")
            check(controller.selectedNetworkIDs.isEmpty && controller.autoJoinEnabled,
                  "An expired target is not selectable, and preferences remain available for a newly verified network")
            controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            await controller.refreshOnce()
            check(radio.joins == 1 && controller.status == .joined, "A freshly verified target resumes recovery")
        }
        for useCache in [false, true] {
            let clock = ManualClock(), radio = FakeRadio()
            let due = WiFiRecoveryNetwork(id: first.id, ssid: first.ssid, displayName: first.displayName,
                                          validThrough: clock.now().timeIntervalSince1970 + 1)
            if useCache {
                radio.scanError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
                radio.cachedResults = [open]
                radio.onCache = { clock.advance(2) }
            } else {
                radio.results = [open]
                radio.onScan = { clock.advance(2) }
            }
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let result = await service.recover(.init(networks: [due], allowPowerOn: false), authorization: .init())
            check(result == .noSelection && radio.joins == 0 && radio.scanned.count == 1,
                  "Expiry during a directed scan or a busy-radio cache read blocks association")
            let repeated = await service.recover(.init(networks: [due], allowPowerOn: false), authorization: .init())
            check(repeated == .noSelection && radio.scanned.count == 1,
                  "Even a direct request with an expired selection cannot trigger another scan")
            let valid = await service.recover(.init(networks: [due, first], allowPowerOn: false), authorization: .init())
            check(valid == .joined && radio.joins == 1, "A distinct valid selection for the same SSID remains usable")
        }
        let connected = FakeRadio(); connected.connection = .connected; connected.results = [open]
        check(await run(connected) == .alreadyConnected, "any existing physical network blocks joining")
        check(connected.scanned.isEmpty && connected.joins == 0 && connected.powers == 0, "connected gate causes zero radio actions")
        let uncertain = FakeRadio(); uncertain.connection = .unknown
        check(await run(uncertain) == .connectionUnclear, "unknown physical state fails closed")
        let permission = FakeRadio(); permission.permitted = false
        check(await run(permission) == .permissionRequired && permission.scanned.isEmpty, "missing permission does not scan or request authorization")
        let powerWithoutSetup = FakeRadio(); powerWithoutSetup.permitted = false; powerWithoutSetup.powered = false
        check(await run(powerWithoutSetup, power: true, networks: []) == .poweredOn,
              "explicit power permission opens an off radio without location permission or an SSID selection")
        check(powerWithoutSetup.powers == 1 && powerWithoutSetup.scanned.isEmpty && powerWithoutSetup.joins == 0,
              "power-only recovery does not scan or associate")
        check(await run(powerWithoutSetup, power: true, networks: []) == .permissionRequired && powerWithoutSetup.scanned.isEmpty,
              "powered-on radio still requires location before any scan")
        let wiredWhileOff = FakeRadio(); wiredWhileOff.connection = .connected
        wiredWhileOff.powered = false; wiredWhileOff.permitted = false
        check(await run(wiredWhileOff, power: true, networks: []) == .alreadyConnected
              && wiredWhileOff.powers == 0 && wiredWhileOff.scanned.isEmpty,
              "an existing wired connection still blocks power-on even without name permission or targets")
        let noTarget = FakeRadio()
        check(await run(noTarget, power: true, networks: []) == .noSelection && noTarget.scanned.isEmpty && noTarget.joins == 0,
              "authorized radio with no selected target never broad-scans or associates")
        let offWithoutPermission = FakeRadio(); offWithoutPermission.permitted = false; offWithoutPermission.powered = false
        check(await run(offWithoutPermission, networks: []) == .wifiOff && offWithoutPermission.powers == 0,
              "missing power permission still preserves an off radio even before setup")
        let powerRevoked = FakeRadio(); powerRevoked.permitted = false; powerRevoked.powered = false
        let powerToken = WiFiRecoveryAuthorization(); powerRevoked.onPower = { powerToken.invalidate() }
        check(await run(powerRevoked, power: true, token: powerToken, networks: []) == .cancelled
              && powerRevoked.powers == 1 && powerRevoked.scanned.isEmpty,
              "revocation during an OS power call discards its result and prevents later scan")
        for change in [WiFiRecoveryFailure.Stage.power, .association] {
            let radio = FakeRadio(), token = WiFiRecoveryAuthorization()
            radio.powered = change != .power
            radio.results = [open]
            radio.beforeRadioChange = { token.invalidate() }
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first, second], allowPowerOn: true), authorization: token)
            check(attempt.result == .cancelled && attempt.failures.isEmpty && radio.powers == 0 && radio.joins == 0
                  && radio.scanned == (change == .power ? [] : [first.ssid]),
                  "Cancellation during final interface lookup prevents the OS call and all fallback: \(change)")
        }
        let off = FakeRadio(); off.powered = false
        check(await run(off) == .wifiOff && off.powers == 0, "power permission defaults off")
        check(await run(off, power: true) == .poweredOn && off.powers == 1 && off.scanned.isEmpty, "explicit power permission permits one power action then waits")
        let cancelled = FakeRadio(); cancelled.results = [open]
        let cancelledToken = WiFiRecoveryAuthorization(); cancelledToken.invalidate()
        check(await run(cancelled, token: cancelledToken) == .cancelled && cancelled.scanned.isEmpty, "invalid generation does no work")
        let late = FakeRadio(); late.results = [open]
        let lateToken = WiFiRecoveryAuthorization(); late.onScan = { lateToken.invalidate() }
        check(await run(late, token: lateToken) == .cancelled && late.joins == 0, "late scan after revocation cannot associate")
        let wiredArrives = FakeRadio(); wiredArrives.results = [open]; wiredArrives.changeAfterScan = .connected
        check(await run(wiredArrives) == .alreadyConnected && wiredArrives.joins == 0, "wired or another Wi-Fi arriving during scan prevents association")
        let unknownArrives = FakeRadio(); unknownArrives.results = [open]; unknownArrives.changeAfterScan = .unknown
        check(await run(unknownArrives) == .connectionUnclear && unknownArrives.joins == 0, "uncertain state after scan prevents association")
        let personal = FakeRadio(); personal.results = [encrypted]
        check(await run(personal) == .systemConnectionRequired && personal.joins == 0, "encrypted Wi-Fi requires system connection without keychain lookup")
        let foreign = FakeRadio(); foreign.results = [.init(id: UUID(), ssid: second.ssid, signal: -10, isOpen: true)]
        check(await run(foreign) == .notFound && foreign.joins == 0, "foreign SSID in directed results is rejected")
        check(foreign.scanned == [first.ssid], "only explicitly selected SSID is scanned")
        do {
            let composed = WiFiRecoveryNetwork(id: first.id, ssid: "Caf\u{e9}", displayName: "A", validThrough: durable)
            let decomposed = WiFiRecoveryNetwork(id: second.id, ssid: "Cafe\u{301}", displayName: "B", validThrough: durable)
            let other = WiFiScanCandidate(id: UUID(), ssid: decomposed.ssid, signal: -15, isOpen: true)
            let radio = FakeRadio(); radio.results = [other]
            check(await run(radio, networks: [composed]) == .notFound && radio.joins == 0,
                  "a visually identical SSID with different bytes is not a selected target")
            radio.scanError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
            radio.cachedResults = [other]
            check(await run(radio, networks: [composed]) == .radioBusy && radio.joins == 0,
                  "cached results also require exact SSID bytes")
            check(await run(radio, networks: [composed, decomposed]) == .joined && radio.joins == 1,
                  "both byte-distinct targets remain reachable when explicitly selected")
            let invalid = WiFiRecoveryNetwork(id: "test-invalid", ssid: "", displayName: "Missing", validThrough: durable)
            let empty = FakeRadio()
            check(await run(empty, networks: [invalid]) == .cancelled && empty.scanned.isEmpty,
                  "invalid empty name never becomes an undirected scan")
        }
        let successful = FakeRadio(); successful.results = [open]
        check(await run(successful) == .joined && successful.joins == 1, "selected open campus Wi-Fi can associate")
        check(!successful.scansOnMain, "blocking CoreWLAN operations execute off main thread")
        let secondOpen = WiFiScanCandidate(id: UUID(), ssid: second.ssid, signal: -30, isOpen: true)
        let fallback = FakeRadio(); fallback.results = [open, secondOpen]; fallback.associationFailures = [first.ssid]
        check(await run(fallback, networks: [first, second]) == .joined && fallback.associated == [first.ssid, second.ssid],
              "a failed association falls back to the next allowed remembered Wi-Fi")
        check(fallback.scanned == [first.ssid, second.ssid], "fallback scans only the next exact allowed SSID")
        let scanFallback = FakeRadio(); scanFallback.results = [secondOpen]; scanFallback.scanFailures = [first.ssid]
        check(await run(scanFallback, networks: [first, second]) == .joined && scanFallback.associated == [second.ssid],
              "a directed scan failure still permits the next allowed remembered Wi-Fi")
        let connectedAfterFailure = FakeRadio(); connectedAfterFailure.results = [open, secondOpen]
        connectedAfterFailure.associationFailures = [first.ssid]
        connectedAfterFailure.onAssociate = { connectedAfterFailure.connection = .connected }
        check(await run(connectedAfterFailure, networks: [first, second]) == .alreadyConnected
              && connectedAfterFailure.scanned == [first.ssid] && connectedAfterFailure.associated == [first.ssid],
              "a user connection arriving during failed association stops every later target")
        let unclearAfterFailure = FakeRadio(); unclearAfterFailure.results = [open, secondOpen]
        unclearAfterFailure.associationFailures = [first.ssid]
        unclearAfterFailure.onAssociate = { unclearAfterFailure.connection = .unknown }
        check(await run(unclearAfterFailure, networks: [first, second]) == .connectionUnclear && unclearAfterFailure.joins == 1,
              "uncertain physical state after an association failure stops fallback")
        let revokedAfterFailure = FakeRadio(); revokedAfterFailure.results = [open, secondOpen]
        revokedAfterFailure.associationFailures = [first.ssid]
        let fallbackToken = WiFiRecoveryAuthorization(); revokedAfterFailure.onAssociate = { fallbackToken.invalidate() }
        check(await run(revokedAfterFailure, token: fallbackToken, networks: [first, second]) == .cancelled
              && revokedAfterFailure.scanned == [first.ssid] && revokedAfterFailure.joins == 1,
              "cancellation during failed association prevents scanning or joining another target")
        let failedThenAbsent = FakeRadio(); failedThenAbsent.results = [open]; failedThenAbsent.associationFailures = [first.ssid]
        check(await run(failedThenAbsent, networks: [first, second]) == .failed && failedThenAbsent.scanned == [first.ssid, second.ssid],
              "an earlier OS failure takes precedence over later not-found results")
        let duplicateTargets = FakeRadio(); duplicateTargets.results = [open, secondOpen]
        duplicateTargets.associationFailures = [first.ssid, second.ssid]
        check(await run(duplicateTargets, networks: [first, first, second]) == .failed
              && duplicateTargets.associated == [first.ssid, second.ssid],
              "each allowed SSID receives at most one association attempt in a recovery round")
        let throwing = FakeRadio(); throwing.failScan = true
        check(await run(throwing) == .failed, "OS error is mapped to generic outcome without its contents")
        for stage in [WiFiRecoveryFailure.Stage.power, .scan, .association] {
            let radio = FakeRadio(); radio.results = [open]
            let error = NSError(domain: CWErrorDomain, code: -3905,
                userInfo: [NSLocalizedDescriptionKey: "private-ssid-and-password", "BSSID": "private-radio"])
            switch stage {
            case .power: radio.powered = false; radio.powerError = error
            case .scan: radio.scanError = error
            case .association: radio.associationError = error
            }
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first], allowPowerOn: true), authorization: .init())
            check(attempt.result == .failed && attempt.failures == [.init(stage: stage, error: error)],
                  "Native failure retains its exact operation stage and bounded code: \(stage)")
            check(attempt.failures.first?.summary == "\(stage.rawValue)/coreWLAN/-3905",
                  "Native failure never exports descriptions, SSIDs or userInfo: \(stage)")
            check(attempt.scans == (stage == .power ? 0 : 1)
                  && attempt.associations == (stage == .association ? 1 : 0),
                  "Native counters distinguish radio, scan and association work: \(stage)")
        }
        let foreignFailure = WiFiRecoveryFailure(stage: .scan,
            error: NSError(domain: "secret-network-name", code: Int.max,
                userInfo: [NSLocalizedDescriptionKey: "do-not-export"]))
        check(foreignFailure.summary == "scan/other/unknown",
              "Unrecognized native domains and unbounded codes cannot enter diagnostics")
        do {
            let radio = FakeRadio(); radio.scanError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
            radio.cachedResults = [secondOpen]
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first, second], allowPowerOn: false), authorization: .init())
            check(attempt.result == .joined && radio.scanned == [first.ssid] && radio.cacheReads == 1,
                  "One busy scan uses the OS cache once without repeating a rejected scan for each target")
            check(radio.associated == [second.ssid] && attempt.cachedTargets == 1,
                  "A later selected open Wi-Fi in the cached results cannot be starved by the first target")
            check(attempt.failures.map(\.summary) == ["scan/posix/16"],
                  "The successful busy-scan fallback retains the precise original native failure")
        }
        let busy = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
        let wrappedBusy = NSError(domain: CWErrorDomain, code: -3905, userInfo: [NSUnderlyingErrorKey: busy])
        let nestedBusy = NSError(domain: CWErrorDomain, code: -3905, userInfo: [
            NSUnderlyingErrorKey: NSError(domain: NSCocoaErrorDomain, code: 0,
                userInfo: [NSUnderlyingErrorKey: POSIXError(.EBUSY)])
        ])
        for error in [busy, wrappedBusy, nestedBusy] {
            let radio = FakeRadio()
            radio.scanErrors[Data(second.ssid.utf8)] = error
            radio.cachedResults = [open]
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first, second], allowPowerOn: false), authorization: .init())
            check(attempt.result == .joined && radio.associated == [first.ssid],
                  "A busy second scan can recover an earlier empty target from the same system results")
            check(radio.scanned == [first.ssid, second.ssid] && radio.cacheReads == 1
                  && radio.cachedRequest == [first.ssid, second.ssid] && attempt.cachedTargets == 1
                  && attempt.scans == 2 && attempt.associations == 1,
                  "Direct and wrapped POSIX busy errors use one cache read and no additional scans")
            check(attempt.failures == [.init(stage: .scan, error: error)],
                  "A wrapped busy error preserves only the original bounded failure for diagnostics")
        }
        do {
            let three = WiFiRecoveryNetwork(id: "record-c", ssid: "Campus C", displayName: "C", validThrough: durable)
            let thirdOpen = WiFiScanCandidate(id: UUID(), ssid: three.ssid, signal: -15, isOpen: true)
            let radio = FakeRadio()
            radio.scanErrors[Data(second.ssid.utf8)] = wrappedBusy
            radio.cachedResults = [thirdOpen, open, open]
            radio.associationFailures = [first.ssid]
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [three, second, first, first], allowPowerOn: false), authorization: .init())
            check(attempt.result == .joined && radio.associated == [first.ssid, three.ssid]
                  && radio.scanned == [first.ssid, second.ssid] && radio.cacheReads == 1
                  && attempt.cachedTargets == 2 && attempt.associations == 2,
                  "A busy scan preserves selected byte order, reaches unscanned targets and never duplicates work")
        }
        enum PriorOutcome: CaseIterable { case encrypted, associationFailure, scanFailure }
        for prior in PriorOutcome.allCases {
            let radio = FakeRadio()
            radio.scanErrors[Data(second.ssid.utf8)] = busy
            radio.cachedResults = [open, secondOpen]
            switch prior {
            case .encrypted: radio.results = [encrypted]
            case .associationFailure: radio.results = [open]; radio.associationFailures = [first.ssid]
            case .scanFailure: radio.scanFailures = [first.ssid]
            }
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first, second], allowPowerOn: false), authorization: .init())
            let expected = prior == .associationFailure ? [first.ssid, second.ssid] : [second.ssid]
            check(attempt.result == .joined && radio.associated == expected && radio.cachedRequest == [second.ssid]
                  && radio.cacheReads == 1 && attempt.cachedTargets == 1,
                  "An old open result cannot override the earlier target's outcome: \(prior)")
        }
        enum ChangeStage: CaseIterable { case directScan, beforeCache, duringCache }
        for source in ChangeStage.allCases {
            let changes: [(WiFiRecoveryResult, (FakeRadio) -> Void)] = [
                (.permissionRequired, { $0.permitted = false }),
                (.wifiOff, { $0.powered = false }),
                (.unavailable, { $0.powered = nil })
            ]
            for (expected, change) in changes {
                let radio = FakeRadio()
                radio.results = [open]; radio.cachedResults = [open]
                if source != .directScan { radio.scanError = wrappedBusy }
                let revoke = { [weak radio] in if let radio { change(radio) } }
                if source == .duringCache { radio.onCache = revoke } else { radio.onScan = revoke }
                check(await run(radio, power: true, networks: [first, second]) == expected
                      && radio.scanned == [first.ssid] && radio.cacheReads == (source == .duringCache ? 1 : 0)
                      && radio.joins == 0 && radio.powers == 0,
                      "A changed radio blocks further work without powering back on: \(source), \(expected)")
            }
        }
        for duringCache in [false, true] {
            let clock = ManualClock(), radio = FakeRadio()
            let due = WiFiRecoveryNetwork(id: first.id, ssid: first.ssid, displayName: first.displayName,
                                          validThrough: clock.now().timeIntervalSince1970 + 1)
            radio.scanErrors[Data(second.ssid.utf8)] = busy
            radio.cachedResults = [open, secondOpen]
            if duringCache { radio.onCache = { clock.advance(2) } }
            else { radio.onScan = { clock.advance(2) } }
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let result = await service.recover(.init(networks: [due, second], allowPowerOn: false), authorization: .init())
            check(result == .joined && radio.associated == [second.ssid] && radio.cacheReads == 1
                  && radio.cachedRequest == (duringCache ? [first.ssid, second.ssid] : [second.ssid]),
                  "An expired earlier target stays ineligible even when another selection remains current")
        }
        do {
            let wrongDomain = NSError(domain: NSCocoaErrorDomain, code: Int(EBUSY))
            let fakeBusy = NSError(domain: CWErrorDomain, code: Int(EBUSY),
                userInfo: [NSUnderlyingErrorKey: wrongDomain, NSLocalizedDescriptionKey: "POSIX EBUSY"])
            let radio = FakeRadio(); radio.scanError = fakeBusy; radio.cachedResults = [open]
            check(await run(radio) == .failed && radio.cacheReads == 0 && radio.joins == 0,
                  "Neither native text nor a wrapped non-POSIX error can trigger a cache read")
            let join = FakeRadio(); join.results = [open, secondOpen]; join.associationError = wrappedBusy
            check(await run(join, networks: [first, second]) == .radioBusy && join.joins == 1
                  && join.cacheReads == 0 && join.scanned == [first.ssid],
                  "A wrapped busy association halts the round without a cache read or retry")
        }
        for unsafe in 0..<5 {
            let radio = FakeRadio(); radio.scanError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
            let token = WiFiRecoveryAuthorization()
            switch unsafe {
            case 0: radio.cachedResults = [secondOpen]
            case 1: radio.cachedResults = [encrypted]
            case 2: radio.cachedResults = [open]; radio.onCache = { token.invalidate() }
            case 3: radio.cachedResults = [open]; radio.onCache = { radio.connection = .connected }
            default: radio.cachedResults = [open]; radio.onCache = { radio.connection = .unknown }
            }
            let result = await CoreWLANRecoveryService(radio: radio).recover(request, authorization: token)
            check(radio.joins == 0 && radio.scanned == [first.ssid] && radio.cacheReads == 1,
                  "Busy-scan fallback preserves exact targets, open security, cancellation and physical guards \(unsafe)")
            check(result == (unsafe < 2 ? .radioBusy : unsafe == 2 ? .cancelled
                : unsafe == 3 ? .alreadyConnected : .connectionUnclear),
                  "Busy-scan fallback reports the actual blocking condition \(unsafe)")
        }
        do {
            let radio = FakeRadio(); radio.scanError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
            let attempt = await CoreWLANRecoveryService(radio: radio).recoverAttempt(
                .init(networks: [first, second], allowPowerOn: false), authorization: .init())
            check(attempt.result == .radioBusy && attempt.scans == 1 && attempt.associations == 0,
                  "A busy device without a safe cached target stops the whole scan round promptly")
            let otherError = FakeRadio(); otherError.scanError = NSError(domain: NSCocoaErrorDomain, code: Int(EBUSY))
            otherError.cachedResults = [open]
            check(await run(otherError) == .failed && otherError.cacheReads == 0 && otherError.joins == 0,
                  "The numeric code alone cannot authorize a cached-target fallback for another error domain")
            let busyJoin = FakeRadio(); busyJoin.results = [open, secondOpen]
            busyJoin.associationError = NSError(domain: NSPOSIXErrorDomain, code: Int(EBUSY))
            check(await run(busyJoin, networks: [first, second]) == .radioBusy && busyJoin.joins == 1
                  && busyJoin.scanned == [first.ssid],
                  "A busy association stops later targets instead of issuing more calls to the occupied radio")
        }
        do {
            let clock = ManualClock(); let radio = FakeRadio(); radio.results = [open]
            radio.associationError = NSError(domain: CWErrorDomain, code: -3909,
                userInfo: [NSLocalizedDescriptionKey: "hidden-ssid-password-and-radio-address"])
            let model = WiFiRecoveryController(preferencesURL: nil, service: CoreWLANRecoveryService(radio: radio),
                startAutomatically: false, requestsSystemPermission: false, monotonicNow: { clock.now().timeIntervalSinceReferenceDate })
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.setAutoJoinEnabled(true)
            for _ in 0..<12 { await model.refreshOnce(); clock.advance(301) }
            let summary = model.diagnosticSummary
            check(summary.contains("scans=1 associations=1") && summary.contains("joined=0 "),
                  "The controller distinguishes attempted association from an actual successful join")
            check(summary.components(separatedBy: "association/coreWLAN/-3909").count == 9,
                  "Native diagnostic history is bounded to the latest eight failures")
            check(!summary.contains("hidden-ssid") && !summary.contains(first.ssid) && !summary.contains(first.id),
                  "Controller diagnostics never retain error descriptions or network identifiers")
            radio.associationError = nil
            await model.refreshOnce()
            check(model.diagnosticSummary.contains("joined=1 "),
                  "A later successful join is counted separately while earlier native failures remain available")
        }
        let noInterface = FakeRadio(); noInterface.powered = nil
        check(await run(noInterface) == .unavailable, "missing interface is handled")
        let invalidSSID = WiFiRecoveryNetwork(id: "record-x", ssid: "", displayName: "", validThrough: durable)
        let invalidResult = await CoreWLANRecoveryService(radio: FakeRadio()).recover(
            .init(networks: [invalidSSID], allowPowerOn: true), authorization: .init())
        check(invalidResult == .cancelled, "empty SSID never produces a broad scan")

        func link(_ active: Bool?, address: Bool = false, running: Bool? = nil,
                  powered: Bool = true, visible: Bool = false, service: Bool = true) -> WiFiPhysicalState {
            CoreWLANRecoveryRadio.classifyLink(powered: powered, visibleAssociation: visible, linkActive: active,
                hasAddress: address, interfaceRunning: running, serviceActive: service)
        }
        check(link(true) == .connected, "redacted SSID with active link remains connected")
        check(link(nil, address: true) == .connected, "redacted SSID with physical IP remains connected")
        check(link(nil) == .unknown && link(nil, service: false) == .unknown, "service state alone cannot prove disconnection")
        check(link(false) == .disconnected, "explicit inactive link can prove disconnection")
        check(link(nil, powered: false) == .disconnected, "powered-off interface is disconnected")
        check(link(false, address: true) == .disconnected, "unplugged stale address is disconnected")
        check(link(nil, address: true, powered: false) == .disconnected, "powered-off Wi-Fi overrides stale IPv6 address")
        check(link(nil, address: true, running: false) == .disconnected, "down interface overrides stale IP address")
        check(link(true, address: false) == .connected, "active link remains connected when IP or SSID is unavailable")
        for address in ["169.254.1.2", "127.0.0.1", "0.0.0.0", "224.0.0.1", "::", "::1", "fe80::1234", "febf::1", "ff02::1"] {
            check(!CoreWLANRecoveryRadio.usableAddress(address), "local or multicast address cannot prove physical connection")
        }
        for address in ["10.0.0.3", "172.30.1.20", "192.168.1.2", "2001:db8::1234", "fd01::1"] {
            check(CoreWLANRecoveryRadio.usableAddress(address), "ordinary physical interface address remains usable evidence")
        }
        check(link(false, visible: true) == .connected, "visible association overrides inactive link")

        // A live connection and the optional prerequisites for the next disconnection remain distinct.
        let readiness = WiFiRecoveryController(preferencesURL: nil, service: PreviewWiFiRecoveryService(),
            startAutomatically: false, requestsSystemPermission: false)
        readiness.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
        readiness.setNetworkSelected(first.id, selected: false)
        readiness.setAutoJoinEnabled(true)
        let permissionMissingStatus = readiness.status
        readiness.requestWiFiNamePermission()
        check(readiness.status == .connected && readiness.setupIssue == .noSelection,
              "an existing connection stays connected while explicit Wi-Fi exclusions remain visible as a setup issue")
        check(permissionMissingStatus == .connected,
              "missing optional Wi-Fi name permission does not mislabel an existing physical connection")

        check(readiness.setupIssue == .noSelection, "explicitly excluding every known Wi-Fi has a distinct setup issue")
        readiness.setNetworkSelected(first.id, selected: true)
        check(readiness.setupIssue == nil && readiness.status == .connected,
              "ready configuration can show the existing physical connection")
        readiness.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
        check(readiness.setupIssue == .noKnownNetworks && readiness.status == .noKnownNetworks,
              "an empty Wi-Fi candidate list has a distinct status instead of asking the user to select from nothing")
        readiness.setAutoJoinEnabled(false)
        check(readiness.status == .disabled && readiness.setupIssue == .noKnownNetworks,
              "master off retains setup information while displaying disabled")
        readiness.applyPermissionStatus(.denied)
        check(readiness.setupIssue == .permissionRequired, "denied permission remains an actionable setup issue")

        // Displaying an empty optional Wi-Fi list must not change the user's saved choices or touch the radio.
        let wiredOnlyURL = directory.appendingPathComponent("wired-only-presentation.json")
        var wiredOnlyPreferences = WiFiRecoveryPreferences()
        wiredOnlyPreferences.autoJoinEnabled = true
        wiredOnlyPreferences.powerOnWhenDisconnected = true
        try wiredOnlyPreferences.write(wiredOnlyURL)
        let wiredOnlyBytes = try Data(contentsOf: wiredOnlyURL)
        let wiredOnlyService = ControlledService()
        let wiredOnly = WiFiRecoveryController(preferencesURL: wiredOnlyURL, service: wiredOnlyService,
            startAutomatically: false, requestsSystemPermission: false)
        wiredOnly.applyPermissionStatus(.authorized)
        wiredOnly.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [])
        check(wiredOnly.hasExistingConnection && wiredOnly.status == .connected && wiredOnly.setupIssue == .noKnownNetworks,
              "a wired-only user sees the existing connection separately from the missing optional Wi-Fi list")
        await wiredOnly.refreshOnce()
        check(await wiredOnlyService.count == 0,
              "an existing wired connection prevents every radio service call even with both saved switches enabled and no Wi-Fi names")
        check(try wiredOnly.autoJoinEnabled && wiredOnly.powerOnWhenDisconnected && Data(contentsOf: wiredOnlyURL) == wiredOnlyBytes,
              "empty-list presentation preserves both enabled switches and their original preference bytes")
        wiredOnly.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
        check(!wiredOnly.hasExistingConnection && wiredOnly.status == .noKnownNetworks && wiredOnly.setupIssue == .noKnownNetworks,
              "without a connection or Wi-Fi candidates, the status explains that no names are saved instead of asking for a selection")
        check(try Data(contentsOf: wiredOnlyURL) == wiredOnlyBytes,
              "a missing connection changes presentation without rewriting optional Wi-Fi preferences")

        // Remembered Wi-Fi is eligible by default; explicit exclusions persist without plaintext SSIDs.
        let url = directory.appendingPathComponent("wifi-recovery.json")
        check(try WiFiRecoveryPreferences.read(url) == WiFiRecoveryPreferences(), "missing preferences use disabled defaults")
        let controller = WiFiRecoveryController(preferencesURL: url, service: PreviewWiFiRecoveryService(), startAutomatically: false, requestsSystemPermission: false)
        check(!controller.autoJoinEnabled && !controller.powerOnWhenDisconnected, "both controller switches default off")
        controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
        check(controller.selectedNetworkIDs == [first.id, second.id], "all app-remembered Wi-Fi is eligible without duplicate selection")
        controller.setNetworkSelected(second.id, selected: false)
        controller.setAutoJoinEnabled(true)
        controller.setPowerOnWhenDisconnected(true)
        check(controller.selectedNetworkIDs == [first.id], "explicit opt-out removes only the chosen remembered Wi-Fi")
        let saved = try WiFiRecoveryPreferences.read(url)
        check(saved.autoJoinEnabled && saved.powerOnWhenDisconnected && saved.excludedNetworkIDs == [second.id] && saved.selections.isEmpty, "settings round trip atomically")
        let bytes = try Data(contentsOf: url)
        check(!String(decoding: bytes, as: UTF8.self).contains(first.ssid), "preferences do not duplicate plaintext SSID")
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        check((attributes[.posixPermissions] as? NSNumber)?.intValue == 0o600, "preferences mode is 0600")
        let renamed = WiFiRecoveryNetwork(id: first.id, ssid: first.ssid, displayName: "新显示名", validThrough: durable)
        controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [renamed, second])
        check(controller.selectedNetworkIDs == [first.id], "display rename preserves explicit selection")
        let changedSSID = WiFiRecoveryNetwork(id: first.id, ssid: "Different SSID", displayName: first.displayName, validThrough: durable)
        controller.setNetworkSelected(first.id, selected: false)
        controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID, second])
        check(controller.selectedNetworkIDs.isEmpty, "same record ID with changed SSID cannot erase an explicit opt-out")
        check(try WiFiRecoveryPreferences.read(url).excludedNetworkIDs == [first.id, second.id], "SSID changes preserve stored exclusions")
        controller.setNetworkSelected(second.id, selected: true)
        controller.setAutoJoinEnabled(false)
        check(controller.selectedNetworkIDs == [second.id] && controller.powerOnWhenDisconnected, "master off retains choices and independent power preference")
        controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
        check(controller.selectedNetworkIDs.isEmpty, "forgetting memory removes selection")

        controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID, second])
        check(controller.selectedNetworkIDs == [second.id], "temporary missing name metadata cannot erase an opt-out")
        let reloaded = WiFiRecoveryController(preferencesURL: url, service: PreviewWiFiRecoveryService(),
            startAutomatically: false, requestsSystemPermission: false)
        reloaded.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID, second])
        check(reloaded.selectedNetworkIDs == [second.id], "per-network exclusions survive restart")
        reloaded.setNetworkSelected(first.id, selected: true)
        check(reloaded.selectedNetworkIDs == [first.id, second.id], "a remembered Wi-Fi can be explicitly allowed again")

        let mergeURL = directory.appendingPathComponent("merge-exclusions.json")
        let merge = WiFiRecoveryController(preferencesURL: mergeURL, service: PreviewWiFiRecoveryService(),
            startAutomatically: false, requestsSystemPermission: false)
        merge.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first, second])
        check(merge.preserveExclusionsBeforeMerging([]) && merge.preserveExclusionsBeforeMerging([first.id]),
              "A refresh without consolidation has no preference side effect")
        check(merge.preserveExclusionsBeforeMerging([first.id, second.id]) && merge.selectedNetworkIDs == [first.id, second.id]
              && !FileManager.default.fileExists(atPath: mergeURL.path),
              "Consolidation without opt-outs does not write or change selection")
        merge.setNetworkSelected(second.id, selected: false)
        check(merge.preserveExclusionsBeforeMerging([first.id, second.id]) && merge.selectedNetworkIDs.isEmpty,
              "One excluded duplicate prevents both possible retained identities from automatic finding")
        check(Set(try WiFiRecoveryPreferences.read(mergeURL).excludedNetworkIDs ?? []) == [first.id, second.id],
              "The entire consolidation group's opt-out is durable before memory changes")

        // Decode old schema 1 files without the new optional exclusion field.
        for hadChoice in [false, true] {
            let legacyURL = directory.appendingPathComponent("legacy-\(hadChoice).json")
            let legacyChoices: [[String: String]] = hadChoice ? [["id": first.id, "ssidDigest": first.ssidDigest]] : []
            let oldData = try JSONSerialization.data(withJSONObject: ["schemaVersion": 1, "autoJoinEnabled": true,
                "powerOnWhenDisconnected": false, "selections": legacyChoices])
            try oldData.write(to: legacyURL)
            check(try WiFiRecoveryPreferences.read(legacyURL).excludedNetworkIDs == nil,
                  "old preferences decode without the optional exclusion field \(hadChoice)")
            let legacy = WiFiRecoveryController(preferencesURL: legacyURL, service: PreviewWiFiRecoveryService(),
                startAutomatically: false, requestsSystemPermission: false)
            legacy.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
            check(try Data(contentsOf: legacyURL) == oldData,
                  "empty metadata does not prematurely consume a legacy allowlist \(hadChoice)")
            legacy.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
            check(legacy.selectedNetworkIDs == (hadChoice ? [first.id] : [first.id, second.id]),
                  "old explicit range is preserved while an old empty list adopts remembered targets \(hadChoice)")
            let migrated = try WiFiRecoveryPreferences.read(legacyURL)
            check(migrated.excludedNetworkIDs == (hadChoice ? [second.id] : []) && migrated.selections.isEmpty,
                  "legacy migration persists exclusions and retires the old allowlist \(hadChoice)")
        }
        let readOnlyURL = directory.appendingPathComponent("legacy-read-only.json")
        let readOnlyBytes = try JSONSerialization.data(withJSONObject: ["schemaVersion": 1, "autoJoinEnabled": true,
            "powerOnWhenDisconnected": true, "selections": []])
        try readOnlyBytes.write(to: readOnlyURL)
        let readOnlyService = ControlledService()
        let readOnlyModel = WiFiRecoveryController(preferencesURL: readOnlyURL, service: readOnlyService,
            startAutomatically: true, requestsSystemPermission: false, preferencesReadOnly: true)
        readOnlyModel.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
        check(try Data(contentsOf: readOnlyURL) == readOnlyBytes,
              "read-only legacy setup displays remembered targets without writing migration bytes")
        check(readOnlyModel.autoJoinEnabled && readOnlyModel.powerOnWhenDisconnected
              && readOnlyModel.selectedNetworkIDs == [first.id, second.id],
              "read-only preferences preserve saved switch values and present migrated targets in memory")
        readOnlyModel.setAutoJoinEnabled(false)
        readOnlyModel.setPowerOnWhenDisconnected(false)
        readOnlyModel.setNetworkSelected(first.id, selected: false)
        check(!readOnlyModel.preserveExclusionsBeforeMerging([first.id, second.id]),
              "Read-only controller refuses a memory consolidation preference transaction")
        readOnlyModel.requestWiFiNamePermission()
        check(readOnlyModel.autoJoinEnabled && readOnlyModel.powerOnWhenDisconnected
              && readOnlyModel.selectedNetworkIDs == [first.id, second.id],
              "read-only mutator calls cannot change saved or visible recovery choices")
        check(readOnlyModel.permissionStatus == .notRequested,
              "read-only permission button does not request or simulate authorization")
        // Even a caller supplying an allowed recovery context cannot bypass this storage mode.
        readOnlyModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
        await readOnlyModel.refreshOnce()
        try? await Task.sleep(for: .milliseconds(20))
        check(await readOnlyService.count == 0, "read-only controller cannot enter a radio service despite enabled saved switches")
        check(try Data(contentsOf: readOnlyURL) == readOnlyBytes,
              "read-only update, permission, preference and refresh paths leave the original bytes unchanged")

        let mismatchURL = directory.appendingPathComponent("legacy-mismatched-ssid.json")
        var mismatch = WiFiRecoveryPreferences(); mismatch.excludedNetworkIDs = nil
        mismatch.selections = [.init(id: first.id, ssidDigest: first.ssidDigest)]
        try mismatch.write(mismatchURL)
        let mismatchModel = WiFiRecoveryController(preferencesURL: mismatchURL, service: PreviewWiFiRecoveryService(),
            startAutomatically: false, requestsSystemPermission: false)
        mismatchModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID])
        check(mismatchModel.selectedNetworkIDs.isEmpty, "legacy explicit selection does not migrate across a changed SSID")

        for excluded in [[" "], ["valid", "valid"], ["line\nbreak"], (0..<65).map { "record-\($0)" }] {
            var invalid = WiFiRecoveryPreferences(); invalid.excludedNetworkIDs = excluded
            var rejected = false
            do { try invalid.validate() } catch { rejected = true }
            check(rejected, "exclusion metadata rejects noncanonical, duplicate or unbounded IDs")
        }
        let fullExclusionsURL = directory.appendingPathComponent("full-exclusions.json")
        var fullExclusions = WiFiRecoveryPreferences(); fullExclusions.autoJoinEnabled = true
        fullExclusions.excludedNetworkIDs = (0..<64).map { "excluded-\($0)" }
        try fullExclusions.write(fullExclusionsURL)
        let fullModel = WiFiRecoveryController(preferencesURL: fullExclusionsURL, service: PreviewWiFiRecoveryService(),
            startAutomatically: false, requestsSystemPermission: false)
        fullModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        fullModel.setNetworkSelected(first.id, selected: false)
        check(!fullModel.autoJoinEnabled && fullModel.errorMessage != nil,
              "full exclusion storage stops recovery instead of dropping any earlier opt-out")
        check(try WiFiRecoveryPreferences.read(fullExclusionsURL).excludedNetworkIDs?.count == 64,
              "exclusion history stays bounded when its safety limit is reached")
        check(!fullModel.preserveExclusionsBeforeMerging(["excluded-0", first.id]) && !fullModel.autoJoinEnabled,
              "Exclusion capacity exhaustion stops consolidation without dropping older choices")

        for (index, data) in [Data("broken".utf8), Data("{\"schemaVersion\":2,\"autoJoinEnabled\":true,\"powerOnWhenDisconnected\":true,\"selections\":[]}".utf8), Data(repeating: 1, count: 16_385)].enumerated() {
            let badURL = directory.appendingPathComponent("bad-\(index).json")
            try data.write(to: badURL)
            let broken = WiFiRecoveryController(preferencesURL: badURL, service: PreviewWiFiRecoveryService(), startAutomatically: false, requestsSystemPermission: false)
            broken.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            broken.setAutoJoinEnabled(true)
            check(broken.preferencesUnreadable && !broken.autoJoinEnabled && !broken.powerOnWhenDisconnected, "corrupt or unknown preferences disable actions \(index)")
            check(broken.setupIssue == .unreadable, "unreadable preferences remain visible in setup \(index)")
            check(try Data(contentsOf: badURL) == data, "unreadable original remains intact \(index)")
        }

        let externallyChangedURL = directory.appendingPathComponent("externally-changed.json")
        let externallyChanged = WiFiRecoveryController(preferencesURL: externallyChangedURL,
            service: PreviewWiFiRecoveryService(), startAutomatically: false, requestsSystemPermission: false)
        externallyChanged.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        externallyChanged.setNetworkSelected(first.id, selected: true)
        let unexpectedBytes = Data("external invalid schema".utf8)
        try unexpectedBytes.write(to: externallyChangedURL)
        externallyChanged.setAutoJoinEnabled(true)
        check(externallyChanged.preferencesUnreadable && !externallyChanged.autoJoinEnabled,
              "file corrupted after launch disables recovery before a later save")
        check(try Data(contentsOf: externallyChangedURL) == unexpectedBytes, "later save preserves externally damaged file")
        var simulatedCallbacks = 0
        externallyChanged.onWiFiNamePermissionChanged = { simulatedCallbacks += 1 }
        externallyChanged.requestWiFiNamePermission()
        check(externallyChanged.permissionStatus == .authorized && simulatedCallbacks == 1,
              "preview permission button simulates state without creating a location manager")

        // Revocation must still take effect when the local file becomes unwritable.
        let blockedFolder = directory.appendingPathComponent("blocked")
        let blockedURL = blockedFolder.appendingPathComponent("wifi-recovery.json")
        let blocked = WiFiRecoveryController(preferencesURL: blockedURL, service: PreviewWiFiRecoveryService(), startAutomatically: false, requestsSystemPermission: false)
        blocked.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        blocked.setNetworkSelected(first.id, selected: true); blocked.setAutoJoinEnabled(true)
        let backupFolder = directory.appendingPathComponent("blocked-preserved")
        try FileManager.default.moveItem(at: blockedFolder, to: backupFolder)
        try Data("not a directory".utf8).write(to: blockedFolder)
        blocked.setAutoJoinEnabled(false)
        check(!blocked.autoJoinEnabled && blocked.errorMessage != nil, "disable remains effective after disk write failure")
        blocked.setNetworkSelected(first.id, selected: false)
        check(blocked.selectedNetworkIDs.isEmpty, "network revocation remains effective after disk write failure")
        blocked.setAutoJoinEnabled(true)
        check(!blocked.autoJoinEnabled, "failed persistence cannot enable recovery")
        check(try WiFiRecoveryPreferences.read(backupFolder.appendingPathComponent("wifi-recovery.json")).autoJoinEnabled,
              "write failure does not corrupt previously saved data")
        blocked.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
        check(!blocked.preserveExclusionsBeforeMerging([first.id, second.id]) && blocked.selectedNetworkIDs.isEmpty,
              "Failed consolidation preference save still excludes every group member in memory")

        // Controller cancellation reaches the exact token the real serial service checks after its scan.
        let scanGate = BlockingScan()
        let slowRadio = FakeRadio(); slowRadio.results = [open]
        slowRadio.onScan = { scanGate.block() }
        let integrated = WiFiRecoveryController(preferencesURL: nil,
            service: CoreWLANRecoveryService(radio: slowRadio), startAutomatically: false, requestsSystemPermission: false)
        integrated.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        integrated.requestWiFiNamePermission()
        integrated.setNetworkSelected(first.id, selected: true); integrated.setAutoJoinEnabled(true)
        let integratedTask = Task { await integrated.refreshOnce() }
        var sawScan = false
        for _ in 0..<1000 {
            if scanGate.started { sawScan = true; break }
            try? await Task.sleep(for: .milliseconds(1))
        }
        check(sawScan, "real service begins its blocking scan on the serial queue")
        integrated.setAutoJoinEnabled(false)
        scanGate.resume(); await integratedTask.value
        check(slowRadio.joins == 0 && integrated.status == .disabled,
              "turning off during real service scan prevents later association and success publication")

        // Real controller operations with a deferred in-memory service.
        func configured(_ service: ControlledService, automatic: Bool = false,
                        delays: [TimeInterval] = [15], clock: ManualClock? = nil,
                        sleeper: ManualRetrySleeper? = nil) -> WiFiRecoveryController {
            let model = WiFiRecoveryController(preferencesURL: nil, service: service, startAutomatically: automatic,
                requestsSystemPermission: false, retryDelays: delays, protectedRetryDelays: delays, monotonicNow: { clock?.now().timeIntervalSinceReferenceDate ?? ProcessInfo.processInfo.systemUptime },
                retrySleep: { seconds in
                    if let sleeper { try await sleeper.sleep(seconds) }
                    else { try await Task.sleep(for: .seconds(seconds)) }
                })
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.requestWiFiNamePermission()
            model.setNetworkSelected(first.id, selected: true)
            model.setAutoJoinEnabled(true)
            return model
        }
        func waitForCall(_ service: ControlledService, count: Int = 1) async {
            for _ in 0..<1000 {
                if await service.count >= count { return }
                try? await Task.sleep(for: .milliseconds(1))
            }
            fatalError("service did not start")
        }
        for reason in 0..<6 {
            let service = ControlledService(); let model = configured(service)
            let task = Task { await model.refreshOnce() }
            await waitForCall(service)
            check(await service.latestValid, "operation starts with valid generation \(reason)")
            switch reason {
            case 0: model.setAutoJoinEnabled(false)
            case 1: model.setNetworkSelected(first.id, selected: false)
            case 2: model.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 3: model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            case 4: model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
            default: model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID])
            }
            check(!(await service.latestValid), "off, revoke, hold, connection, sleep or SSID change invalidates in-flight operation \(reason)")
            await model.refreshOnce()
            check(await service.count == 1, "pending operation cannot overlap with another refresh \(reason)")
            await service.release(); await task.value
            check(model.status != .joined, "late result cannot publish success after invalidation \(reason)")
        }
        let powerService = ControlledService(); let powerModel = configured(powerService)
        powerModel.setPowerOnWhenDisconnected(true)
        let powerTask = Task { await powerModel.refreshOnce() }; await waitForCall(powerService)
        check(await powerService.latestRequest?.allowPowerOn == true, "independent power choice reaches service")
        powerModel.setPowerOnWhenDisconnected(false)
        check(!(await powerService.latestValid), "power toggle off invalidates pending power or join")
        await powerService.release(.poweredOn); await powerTask.value

        let blockingService = ControlledService(); let blockingModel = configured(blockingService)
        for flags in [(false, false, false), (true, true, false), (true, false, true)] {
            blockingModel.updateContext(allowRecovery: flags.0, hasPhysicalConnection: flags.1, sleeping: flags.2, allowedNetworks: [first])
            await blockingModel.refreshOnce()
        }
        check(await blockingService.count == 0, "hold, existing connection and sleep all prevent service entry")
        let emptyService = ControlledService()
        let emptyModel = WiFiRecoveryController(preferencesURL: nil, service: emptyService, startAutomatically: false, requestsSystemPermission: false)
        emptyModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
        emptyModel.setPowerOnWhenDisconnected(true); await emptyModel.refreshOnce()
        check(await emptyService.count == 0, "power permission alone never runs recovery")
        emptyModel.setAutoJoinEnabled(true)
        let emptyTask = Task { await emptyModel.refreshOnce() }
        await waitForCall(emptyService)
        let emptyRequest = await emptyService.latestRequest
        check(emptyRequest?.networks.isEmpty == true && emptyModel.selectedNetworkIDs.isEmpty,
              "power-only recovery never invents an unremembered target")
        check(emptyRequest?.allowPowerOn == true, "independent power permission reaches a service without selected targets")
        await emptyService.release(.permissionRequired); await emptyTask.value

        // The same live controller becomes ready without restarting or a manual refresh.
        let setupService = ControlledService()
        let setupModel = WiFiRecoveryController(preferencesURL: nil, service: setupService,
            startAutomatically: true, requestsSystemPermission: false, retryDelays: [2])
        setupModel.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
        setupModel.setAutoJoinEnabled(true); setupModel.setPowerOnWhenDisconnected(true)
        try? await Task.sleep(for: .milliseconds(20))
        check(await setupService.count == 0 && setupModel.status == .connected && setupModel.setupIssue == .permissionRequired,
              "an existing connection is reported accurately while optional permission remains incomplete and no service starts")
        setupModel.requestWiFiNamePermission()
        check(await setupService.count == 0 && setupModel.status == .connected && setupModel.selectedNetworkIDs == [first.id],
              "permission completes remembered-network setup without a duplicate target-selection step")
        check(setupModel.setupIssue == nil && setupModel.status == .connected,
              "default remembered targets are ready while an existing connection is preserved")
        setupModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        await waitForCall(setupService)
        let scheduledRequest = await setupService.latestRequest
        check(scheduledRequest?.networks == [first] && scheduledRequest?.allowPowerOn == true,
              "disconnect after live setup automatically starts the selected target and power policy")
        setupModel.setAutoJoinEnabled(false); await setupService.release()

        let permissionService = ControlledService()
        let permissionModel = WiFiRecoveryController(preferencesURL: nil, service: permissionService,
            startAutomatically: true, requestsSystemPermission: false, retryDelays: [2])
        permissionModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
        permissionModel.setNetworkSelected(first.id, selected: true); permissionModel.setAutoJoinEnabled(true)
        try? await Task.sleep(for: .milliseconds(20))
        check(await permissionService.count == 0 && permissionModel.status == .permissionRequired,
              "persisted selected targets still require permission before service entry")
        var permissionChanges = 0
        permissionModel.onWiFiNamePermissionChanged = { permissionChanges += 1 }
        permissionModel.requestWiFiNamePermission()
        await waitForCall(permissionService)
        check(permissionChanges == 1, "a real permission transition notifies the name refresh observer")
        permissionModel.applyPermissionStatus(.authorized)
        permissionModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [renamed])
        permissionModel.setNetworkSelected(first.id, selected: true)
        check(await permissionService.latestValid && permissionModel.status == .searching && permissionChanges == 1,
              "unchanged permission callbacks, display rename and repeated selection do not cancel an active search")
        permissionModel.applyPermissionStatus(.denied)
        check(!(await permissionService.latestValid) && permissionModel.status == .permissionRequired,
              "revoked permission immediately invalidates a pending search")
        await permissionService.release(.joined)
        try? await Task.sleep(for: .milliseconds(20))
        check(await permissionService.count == 1 && permissionModel.status == .permissionRequired,
              "late success after permission revocation neither publishes nor schedules")
        permissionModel.requestWiFiNamePermission()
        await waitForCall(permissionService, count: 2)
        check(await permissionService.latestValid, "re-granting permission starts promptly without a restart")
        permissionModel.setAutoJoinEnabled(false); await permissionService.release()

        // Master enable uses the app-remembered list directly, with no second selection ceremony.
        for excludeFirst in [false, true] {
            let radio = FakeRadio()
            radio.results = [open, .init(id: UUID(), ssid: second.ssid, signal: -30, isOpen: true)]
            let service = ObservedRadioService(radio)
            let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: true, requestsSystemPermission: false, retryDelays: [2])
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
            if excludeFirst { model.setNetworkSelected(first.id, selected: false) }
            model.requestWiFiNamePermission()
            model.setAutoJoinEnabled(true)
            for _ in 0..<1000 {
                if await service.results.count >= 1 { break }
                try? await Task.sleep(for: .milliseconds(1))
            }
            model.setAutoJoinEnabled(false)
            check(await service.results.first == .joined,
                  "master enable automatically associates an eligible remembered network \(excludeFirst)")
            check(radio.scanned == [excludeFirst ? second.ssid : first.ssid] && radio.joins == 1,
                  "automatic association honors optional per-network exclusions \(excludeFirst)")
        }

        // Automatic power recovery reaches the real serialized service with no permission or target.
        let bareRadio = FakeRadio(); bareRadio.permitted = false; bareRadio.powered = false
        let bareService = ObservedRadioService(bareRadio)
        let bareModel = WiFiRecoveryController(preferencesURL: nil, service: bareService,
            startAutomatically: true, requestsSystemPermission: false, retryDelays: [0.02, 2])
        bareModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
        bareModel.setPowerOnWhenDisconnected(true); bareModel.setAutoJoinEnabled(true)
        for _ in 0..<1000 {
            if await bareService.results.count >= 3 { break }
            try? await Task.sleep(for: .milliseconds(1))
        }
        bareModel.setAutoJoinEnabled(false)
        let bareResults = await bareService.results
        check(bareResults.prefix(3) == [.poweredOn, .permissionRequired, .permissionRequired],
              "automatic controller powers on then promptly checks incomplete setup without escalating scan backoff")
        check(bareRadio.powers == 1 && bareRadio.scanned.isEmpty && bareRadio.joins == 0,
              "automatic bare setup performs one permitted power action and zero scans or associations")
        check(bareModel.permissionStatus == .notRequested && bareModel.setupIssue == .permissionRequired,
              "power recovery never grants or requests name permission")

        // Revoke while the serial service is inspecting power, before it may enter setPowerOn.
        for reason in 0..<5 {
            let powerGate = BlockingScan()
            let radio = FakeRadio(); radio.powered = false; radio.permitted = false
            radio.onPowerState = { powerGate.block() }
            let model = WiFiRecoveryController(preferencesURL: nil, service: CoreWLANRecoveryService(radio: radio),
                startAutomatically: false, requestsSystemPermission: false)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
            model.setPowerOnWhenDisconnected(true); model.setAutoJoinEnabled(true)
            let task = Task { await model.refreshOnce() }
            var reachedPower = false
            for _ in 0..<1000 {
                if powerGate.started { reachedPower = true; break }
                try? await Task.sleep(for: .milliseconds(1))
            }
            check(reachedPower, "power-only recovery reaches its pre-action check \(reason)")
            switch reason {
            case 0: model.setAutoJoinEnabled(false)
            case 1: model.setPowerOnWhenDisconnected(false)
            case 2: model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [])
            case 3: model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [])
            default: model.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [])
            }
            powerGate.resume(); await task.value
            check(radio.powers == 0 && radio.scanned.isEmpty && radio.joins == 0,
                  "master, power permission, sleep, physical connection or pause revokes pending power-on \(reason)")
        }

        // Barriers wait for work to enter a known state; retry time is entirely virtual.
        func waitUntil(_ title: String, _ condition: @MainActor () async -> Bool) async {
            for _ in 0..<1000 {
                if await condition() { return }
                try? await Task.sleep(for: .milliseconds(1))
            }
            fatalError("barrier did not complete: \(title)")
        }
        func nextTicket(_ sleeper: ManualRetrySleeper, after previous: UUID? = nil) async -> ManualRetrySleeper.Ticket {
            await waitUntil("retry registration") {
                await sleeper.tickets().contains { $0.id != previous }
            }
            return await sleeper.tickets().first { $0.id != previous }!
        }

        // An explicit lookup never owns a persistent preference, even while the radio is busy.
        for reason in 0..<5 {
            let local = url.deletingLastPathComponent().appendingPathComponent("once-\(reason).json")
            let service = ControlledService()
            let controller = WiFiRecoveryController(preferencesURL: local, service: service,
                startAutomatically: true, requestsSystemPermission: false)
            controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            controller.requestWiFiNamePermission()
            controller.setNetworkSelected(first.id, selected: true)
            controller.setAutoJoinEnabled(false)
            let before = try? Data(contentsOf: local)
            controller.searchOnce()
            controller.searchOnce()
            await waitForCall(service)
            check(!controller.autoJoinEnabled && controller.status == .searching, "One lookup leaves the persistent choice off")
            check((try? Data(contentsOf: local)) == before, "No intermediate preference write")
            if reason == 2 { controller.cancelCurrentSearch() }
            if reason == 3 {
                controller.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            }
            if reason == 4 { controller.setAutoJoinEnabled(true) }
            if reason >= 2 { check(!(await service.latestValid), "Revoked one-time lookup cannot publish a result") }
            await service.release(reason == 1 ? .notFound : .joined)
            if reason == 4 {
                await waitForCall(service, count: 2)
                check(controller.autoJoinEnabled, "An explicit preference change wins over a late lookup")
                controller.setAutoJoinEnabled(false)
                await service.release()
            } else {
                await waitUntil("one-time result") { controller.status != .searching }
                check(controller.status == (reason == 0 ? .joined : reason == 1 ? .failed : .disabled),
                      "Completed, empty, cancelled and superseded searches settle independently")
                check((try? Data(contentsOf: local)) == before && !controller.autoJoinEnabled, "No preference change after lookup")
                check(await service.count == 1, "A single action starts one search without rearming")
            }
        }

        // A revoked OS scan can still occupy the radio after the user sees Find again.
        for reason in 0..<5 {
            let service = ControlledService()
            let controller = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: true, requestsSystemPermission: false)
            controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            controller.requestWiFiNamePermission()
            controller.searchOnce()
            await waitForCall(service)
            controller.cancelCurrentSearch()
            for _ in 0..<12 { controller.searchOnce() }
            check(controller.status == .searching && !controller.autoJoinEnabled,
                  "An explicit one-time retry is visible while the cancelled scan drains")
            check(await service.count == 1, "Repeated one-time retries cannot overlap the revoked scan")
            check(!(await service.latestValid), "Retry cannot revive the revoked authorization")
            switch reason {
            case 1: controller.cancelCurrentSearch()
            case 2:
                for connected in [true, false] {
                    controller.updateContext(allowRecovery: true, hasPhysicalConnection: connected, sleeping: false, allowedNetworks: [first])
                }
            case 3: controller.applyPermissionStatus(.denied)
            case 4: controller.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [second])
            default: break
            }
            await service.release(.joined)
            if reason == 0 {
                await waitForCall(service, count: 2)
                check(await service.validCalls(2), "The retry gets a fresh authorization after the old call returns")
                await service.release(.radioBusy)
            }
            await waitUntil("one-time retry settled") { controller.diagnosticSummary.contains("stage=idle") }
            check(await service.count == (reason == 0 ? 2 : 1), "No extra scan after a busy result or a revoked retry \(reason)")
            check(controller.status == (reason == 0 ? .failed : .disabled) && !controller.autoJoinEnabled
                  && controller.diagnosticSummary.contains("joined=0 "), "Late success is discarded without enabling automatic recovery")
        }

        // Radio power-on alone has not searched for a network. A single manual
        // request may scan once after warm-up, unless its context is revoked.
        for reason in 0..<5 {
            let clock = ManualClock(), sleeper = ManualRetrySleeper(clock), service = ControlledService()
            let controller = configured(service, clock: clock, sleeper: sleeper)
            controller.setPowerOnWhenDisconnected(true)
            controller.setAutoJoinEnabled(false)
            controller.observeRadioPower(false)
            controller.searchOnce()
            await waitForCall(service)
            check(await service.latestRequest?.allowPowerOn == true, "Power explicitly allowed")
            await service.release(.poweredOn)
            let wake = await nextTicket(sleeper)
            check(wake.deadline == clock.now().addingTimeInterval(2) && controller.status == .searching,
                  "Power-on waits in the same cancellable request")
            if reason != 4 { controller.observeRadioPower(true) }
            switch reason {
            case 1: controller.cancelCurrentSearch()
            case 2: controller.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            case 3: controller.applyPermissionStatus(.denied)
            default: break
            }
            clock.set(wake.deadline)
            _ = await sleeper.releaseDue()
            if reason == 0 || reason == 4 {
                await waitForCall(service, count: 2)
                check(await service.latestRequest?.allowPowerOn == false, "Never turn the radio on a second time")
                await service.release(.joined)
            }
            await waitUntil("manual radio release") { controller.diagnosticSummary.contains("stage=idle") }
            let complete = reason == 0 || reason == 4
            check(await service.count == (complete ? 2 : 1), "No scan after cancellation, handover or loss of permission")
            check(controller.status == (complete ? .joined : .disabled) && !controller.autoJoinEnabled,
                  "One-time lookup finishes without enabling automatic recovery")
        }

        // A pre-cancelled wait cannot leak an unresumable continuation.
        let cancelledClock = ManualClock(); let cancelledSleeper = ManualRetrySleeper(cancelledClock)
        let cancelledWait = Task { try await cancelledSleeper.sleep(120) }
        cancelledWait.cancel()
        do { try await cancelledWait.value; check(false, "pre-cancelled retry throws") }
        catch { check(error is CancellationError, "pre-cancelled retry throws") }
        check(await cancelledSleeper.tickets().isEmpty, "pre-registration cancellation leaves no pending retry")
        await cancelledSleeper.cancelAll()

        // A real context transition starts promptly without inheriting an old deadline.
        for reason in 0..<5 {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock)
            let service = ControlledService()
            let model = configured(service, automatic: true, delays: [120, 240], clock: clock, sleeper: sleeper)
            await waitForCall(service)
            await service.release(.notFound)
            let ticket = await nextTicket(sleeper)
            let date = clock.now()
            check(ticket.deadline == date.addingTimeInterval(120) && model.status == .waiting,
                  "failed attempt registers its full virtual backoff \(reason)")
            switch reason {
            case 0:
                model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 1:
                model.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 2:
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 3:
                model.setAutoJoinEnabled(false); model.setAutoJoinEnabled(true)
            default:
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
                model.setNetworkSelected(second.id, selected: true)
            }
            await waitForCall(service, count: 2)
            let isValid = await service.latestValid
            check(clock.now() == date && isValid,
                  "new disconnection, resume, wake, enable or target immediately starts a valid attempt \(reason)")
            check(await sleeper.cancelledAndEmpty(ticket.id),
                  "actual context change cancels the previous retry ticket \(reason)")
            check(await service.cancelledOnEntry == [false, false], "replacement attempt never runs in the cancelled task \(reason)")
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }

        let unchangedClock = ManualClock(); let unchangedSleeper = ManualRetrySleeper(unchangedClock)
        let unchangedService = ControlledService()
        let unchangedModel = configured(unchangedService, automatic: true, delays: [120, 240],
                                        clock: unchangedClock, sleeper: unchangedSleeper)
        await waitForCall(unchangedService)
        let started = unchangedClock.now()
        unchangedClock.advance(300) // The fake service is still pending.
        await unchangedService.release(.notFound)
        let ticket = await nextTicket(unchangedSleeper)
        check(ticket.deadline == unchangedClock.now().addingTimeInterval(120)
              && ticket.deadline != started.addingTimeInterval(120),
              "retry backoff begins when the service completes, not when it starts")
        for reason in 0..<4 {
            switch reason {
            case 0:
                unchangedModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 1:
                unchangedModel.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [renamed])
            case 2: unchangedModel.applyPermissionStatus(.authorized)
            default: unchangedModel.setNetworkSelected(first.id, selected: true)
            }
            check(await unchangedSleeper.tickets() == [ticket],
                  "same context, display rename, unchanged permission or selection preserves ticket ID and absolute deadline \(reason)")
            let historyCount = await unchangedSleeper.history().count
            let callCount = await unchangedService.count
            check(historyCount == 1 && callCount == 1,
                  "no-op neither replaces its retry nor calls the service \(reason)")
        }
        unchangedClock.set(ticket.deadline.addingTimeInterval(-1))
        check(await unchangedSleeper.releaseDue() == 0, "retry is not released before its exact deadline")
        await unchangedModel.refreshOnce()
        let beforeDeadlineCount = await unchangedService.count
        check(await unchangedSleeper.tickets() == [ticket] && beforeDeadlineCount == 1,
              "manual refresh cannot bypass an outstanding retry before its deadline")
        unchangedClock.set(ticket.deadline)
        check(await unchangedSleeper.releaseDue() == 1, "the original retry is released exactly at its deadline")
        await waitForCall(unchangedService, count: 2)
        check(await unchangedService.validCalls(2),
              "the preserved deadline starts exactly one valid retry")
        let originalTaskStates = await unchangedService.cancelledOnEntry
        check(await unchangedSleeper.history() == [ticket] && originalTaskStates == [false, false],
              "harmless updates never cancelled or replaced the original scheduled operation")
        unchangedClock.advance(37)
        let completed = unchangedClock.now()
        await unchangedService.release(.notFound)
        let secondTicket = await nextTicket(unchangedSleeper, after: ticket.id)
        check(secondTicket.deadline == completed.addingTimeInterval(240),
              "the next backoff advances only after the retry service completes")
        check(await unchangedService.count == 2, "a completed retry never creates a tight scan loop")
        unchangedModel.setAutoJoinEnabled(false)
        await waitUntil("disabled retry cancellation") {
            await unchangedSleeper.cancelledAndEmpty(secondTicket.id)
        }
        unchangedClock.set(secondTicket.deadline.addingTimeInterval(100))
        check(await unchangedSleeper.releaseDue() == 0, "master off removes its future retry even after its former deadline")
        await unchangedModel.refreshOnce()
        check(await unchangedService.count == 2, "master off prevents future scheduled scans")
        await unchangedSleeper.cancelAll()

        // Each blocking condition cancels a registered wait without a scan after its old deadline.
        for reason in 0..<5 {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock)
            let service = ControlledService()
            let model = configured(service, automatic: true, delays: [120], clock: clock, sleeper: sleeper)
            await waitForCall(service); await service.release(.notFound)
            let pending = await nextTicket(sleeper)
            switch reason {
            case 0: model.setAutoJoinEnabled(false)
            case 1: model.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 2: model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
            case 3: model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            default: model.applyPermissionStatus(.denied)
            }
            await waitUntil("blocked retry cancellation \(reason)") {
                await sleeper.cancelledAndEmpty(pending.id)
            }
            check(await sleeper.tickets().isEmpty, "off, pause, sleep, connection or revoked permission cancels its wait \(reason)")
            clock.set(pending.deadline.addingTimeInterval(100))
            check(await sleeper.releaseDue() == 0, "cancelled wait has no due continuation \(reason)")
            await model.refreshOnce()
            check(await service.count == 1, "blocked context cannot retry after the former deadline \(reason)")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }

        // An intentionally uncooperative sleeper must not let the cancelled task enter the service.
        let lateClock = ManualClock(); let lateSleeper = ManualRetrySleeper(lateClock, ignoresCancellation: true)
        let lateService = ControlledService()
        let lateModel = configured(lateService, automatic: true, delays: [120], clock: lateClock, sleeper: lateSleeper)
        await waitForCall(lateService); await lateService.release(.notFound)
        let lateTicket = await nextTicket(lateSleeper)
        lateModel.setAutoJoinEnabled(false); lateModel.setAutoJoinEnabled(true)
        await waitUntil("late cancellation observed") { await lateSleeper.cancellationRequested(lateTicket.id) }
        let beforeLateWakeCount = await lateService.count
        check(await lateSleeper.tickets() == [lateTicket] && beforeLateWakeCount == 1,
              "a sleeper that ignores cancellation holds the old task without starting overlapping recovery")
        lateClock.set(lateTicket.deadline)
        check(await lateSleeper.releaseDue() == 1, "the cancelled sleeper can deliberately return late")
        await waitForCall(lateService, count: 2)
        check(await lateService.validCalls(2),
              "late wake skips the cancelled task and starts only a fresh authorized operation")
        let afterLateWakeCount = await lateService.count
        check(await lateSleeper.history() == [lateTicket] && afterLateWakeCount == 2,
              "late completion produces one replacement operation without duplicate service entry")
        lateModel.setAutoJoinEnabled(false); await lateService.release(); await lateSleeper.cancelAll()
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock)
            let service = ControlledService()
            let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: true, requestsSystemPermission: false,
                monotonicNow: { clock.now().timeIntervalSinceReferenceDate }, retrySleep: { try await sleeper.sleep($0) })
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.setAutoJoinEnabled(true)
            await waitForCall(service)
            await service.release(.notFound)
            let retry = await nextTicket(sleeper)
            check(retry.deadline == clock.now().addingTimeInterval(2),
                  "A temporarily missing remembered Wi-Fi retries after two seconds with production defaults")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        for incomplete in [WiFiRecoveryResult.permissionRequired, .noSelection] {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: true, requestsSystemPermission: false,
                monotonicNow: { clock.now().timeIntervalSinceReferenceDate }, retrySleep: { try await sleeper.sleep($0) })
            if incomplete == .noSelection { model.applyPermissionStatus(.authorized) }
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false,
                                allowedNetworks: incomplete == .noSelection ? [] : [first])
            model.observeRadioPower(true)
            model.setPowerOnWhenDisconnected(true); model.setAutoJoinEnabled(true)
            let delays = [2.0, 2, 5, 10, 15, 15]
            for (index, delay) in delays.enumerated() {
                await waitForCall(service, count: index + 1)
                let request = await service.latestRequest
                check(request?.networks.isEmpty == true && request?.allowPowerOn == true,
                      "Incomplete setup only checks power")
                model.cancelCurrentSearch()
                check(await service.latestValid && model.status != .searching && !model.searchCancelled && !model.canRetrySelectedNetworks,
                      "A power-only check is neither a cancellable search nor a manual scan opportunity")
                await service.release(incomplete)
                let retry = await nextTicket(sleeper)
                model.observeRadioPower(true)
                check(retry.deadline == clock.now().addingTimeInterval(delay),
                      "Power checks ease off while setup is incomplete")
                if index + 1 < delays.count {
                    clock.set(retry.deadline); _ = await sleeper.releaseDue()
                }
            }
            if incomplete == .permissionRequired {
                model.applyPermissionStatus(.authorized)
            } else {
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            }
            await waitForCall(service, count: delays.count + 1)
            check(await service.latestRequest?.networks == [first], "Finishing setup wakes the power check immediately")
            await service.release(.notFound)
            let scan = await nextTicket(sleeper)
            check(scan.deadline == clock.now().addingTimeInterval(2), "Power checks never penalize later scans")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        func productionModel(_ service: ControlledService, _ clock: ManualClock,
                             _ sleeper: ManualRetrySleeper, preferencesURL: URL? = nil) -> WiFiRecoveryController {
            let model = WiFiRecoveryController(preferencesURL: preferencesURL, service: service,
                startAutomatically: true, requestsSystemPermission: false,
                monotonicNow: { clock.now().timeIntervalSinceReferenceDate }, retrySleep: { try await sleeper.sleep($0) })
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.setAutoJoinEnabled(true)
            return model
        }
        for removeProtected in [false, true] {
            let clock = ManualClock(), sleeper = ManualRetrySleeper(clock), radio = FakeRadio()
            radio.results = [encrypted]
            let service = CoreWLANRecoveryService(radio: radio, now: { clock.now() })
            let model = WiFiRecoveryController(preferencesURL: nil, service: service, requestsSystemPermission: false,
                now: { clock.now() }, monotonicNow: { clock.now().timeIntervalSinceReferenceDate },
                retrySleep: { try await sleeper.sleep($0) })
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
            model.setAutoJoinEnabled(true)
            let initial = await nextTicket(sleeper)
            check(model.status == .waiting && model.canRetrySelectedNetworks && initial.deadline == clock.now().addingTimeInterval(2),
                  "A protected name cannot impose a password prompt or a protected wait on a missing second target")
            radio.results = []
            clock.set(initial.deadline); _ = await sleeper.releaseDue()
            let retry = await nextTicket(sleeper)
            check(model.status == .waiting && model.canRetrySelectedNetworks && retry.deadline == clock.now().addingTimeInterval(5)
                  && radio.scanned == [first.ssid, second.ssid, second.ssid],
                  "A previous protected observation only suppresses its own scan on a later empty round")
            var pending = retry
            if removeProtected {
                model.setNetworkSelected(first.id, selected: false)
                pending = await nextTicket(sleeper, after: retry.id)
                check(pending.deadline == retry.deadline && model.status == .waiting && model.canRetrySelectedNetworks,
                      "Removing a protected name preserves the ordinary retry of the remaining target")
            }
            radio.results = [open, secondOpen]
            model.retrySelectedNetworks()
            _ = await nextTicket(sleeper, after: pending.id)
            check(model.status == .joined && radio.associated == [second.ssid] && radio.scanned.count == 4,
                  "Manual retry joins only the safe second target even when the first now looks open")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service)
            for (index, delay) in [2.0, 5, 10, 20, 30, 60, 120, 300, 300].enumerated() {
                await service.release(index.isMultiple(of: 2) ? .notFound : .failed)
                let retry = await nextTicket(sleeper)
                check(retry.deadline == clock.now().addingTimeInterval(delay),
                      "Transient target failures use the bounded production retry step \(index)")
                clock.set(retry.deadline.addingTimeInterval(-0.001))
                check(await sleeper.releaseDue() == 0, "Transient retry never runs before its deadline \(index)")
                clock.set(retry.deadline); _ = await sleeper.releaseDue()
                await waitForCall(service, count: index + 2)
            }
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service)
            model.retrySelectedNetworks()
            check(await service.count == 1, "A retry during an association cannot start another scan")
            await service.release(.notFound)
            _ = await nextTicket(sleeper)
            model.retrySelectedNetworks()
            await waitForCall(service, count: 2)
            check(await service.count == 2, "Explicit retry wakes the existing backoff for a missing open network")
            await service.release(.systemConnectionRequired)
            let protected = await nextTicket(sleeper)
            model.retrySelectedNetworks()
            check(model.status == .systemConnectionRequired, "Manual retry never downgrades a secured target")
            clock.set(protected.deadline.addingTimeInterval(-0.001))
            check(await sleeper.releaseDue() == 0, "Manual retry respects the secured network deadline")
            model.setAutoJoinEnabled(false)
            model.retrySelectedNetworks()
            await sleeper.cancelAll()
            check(await service.count == 2, "Disabled Wi-Fi recovery remains disabled")
        }
        for protected in [WiFiRecoveryResult.permissionRequired, .unavailable, .systemConnectionRequired, .connectionUnclear, .wifiOff] {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service); await service.release(protected)
            let retry = await nextTicket(sleeper)
            check(retry.deadline == clock.now().addingTimeInterval(15),
                  "Permission, platform and unclear-link failures retain conservative retry: \(protected)")
            model.observeRadioPower(false)
            check(model.status == .wifiOff && !model.canRetrySelectedNetworks,
                  "Power off keeps protected waits from launching scans: \(protected)")
            model.observeRadioPower(true)
            await waitForCall(service, count: 2)
            check(await service.validCalls(2) && model.status == .searching,
                  "A real off-to-on transition wakes a protected retry exactly once: \(protected)")
            check(await sleeper.cancelledAndEmpty(retry.id), "A real power transition cancels the older protected wait: \(protected)")
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service)
            for (index, delay) in [2.0, 5, 10, 15, 15, 15, 15, 15, 15].enumerated() {
                await service.release(.radioBusy)
                let retry = await nextTicket(sleeper)
                check(retry.deadline == clock.now().addingTimeInterval(delay),
                      "Device-busy retries stay bounded to fifteen seconds without a tight loop \(index)")
                clock.set(retry.deadline); _ = await sleeper.releaseDue()
                await waitForCall(service, count: index + 2)
            }
            await service.release(.notFound)
            let firstScan = await nextTicket(sleeper)
            check(firstScan.deadline == clock.now().addingTimeInterval(2),
                  "A first completed scan after repeated radio contention never inherits a five-minute delay")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            let sequence: [(WiFiRecoveryResult, TimeInterval)] = [
                (.radioBusy, 2), (.notFound, 2), (.radioBusy, 5), (.failed, 5),
                (.radioBusy, 10), (.notFound, 10), (.radioBusy, 15), (.failed, 20),
                (.systemConnectionRequired, 300), (.joined, 2), (.radioBusy, 2), (.notFound, 2)
            ]
            for (index, entry) in sequence.enumerated() {
                await waitForCall(service, count: index + 1)
                check(await service.validCalls(index + 1) && !model.canRetrySelectedNetworks,
                      "Interleaved results never overlap active attempts \(index)")
                await service.release(entry.0)
                let retry = await nextTicket(sleeper)
                check(retry.deadline == clock.now().addingTimeInterval(entry.1),
                      "Contention, target failures and protected waits keep their own timing \(index)")
                if entry.0 == .systemConnectionRequired {
                    model.observeRadioPower(true)
                    model.cancelCurrentSearch()
                    model.retrySelectedNetworks()
                    check(await sleeper.tickets() == [retry] && model.status == .systemConnectionRequired
                          && !model.canRetrySelectedNetworks && !model.searchCancelled,
                          "Initial power samples, cancellation and retries cannot shorten protected waits")
                }
                clock.set(retry.deadline); _ = await sleeper.releaseDue()
            }
            await waitForCall(service, count: sequence.count + 1)
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service)
            await service.release(.joined)
            let confirmation = await nextTicket(sleeper)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            await waitUntil("first join confirmed") { await sleeper.cancelledAndEmpty(confirmation.id) }
            for _ in 0..<8 {
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            }
            await waitForCall(service, count: 2)
            await service.release(.radioBusy)
            let busy = await nextTicket(sleeper)
            check(busy.deadline == clock.now().addingTimeInterval(2) && model.canRetrySelectedNetworks,
                  "A second disconnection after a successful join starts fresh even when the radio is busy")
            clock.set(busy.deadline); _ = await sleeper.releaseDue()
            await waitForCall(service, count: 3)
            await service.release(.notFound)
            let miss = await nextTicket(sleeper)
            check(miss.deadline == clock.now().addingTimeInterval(2),
                  "The second disconnection still gets a prompt real scan after contention")
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
            await waitUntil("sleep removes target retry") { await sleeper.cancelledAndEmpty(miss.id) }
            clock.advance(600)
            check(await sleeper.releaseDue() == 0 && !model.canRetrySelectedNetworks, "No scan is due during sleep")
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
            await waitForCall(service, count: 4)
            for _ in 0..<8 {
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [second, renamed])
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first, second])
            }
            check(await service.validCalls(4), "Reordering or relabeling the same selections never cancels an active search")
            await service.release(.notFound)
            let wake = await nextTicket(sleeper)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [second, first])
            check(await sleeper.tickets() == [wake] && wake.deadline == clock.now().addingTimeInterval(2),
                  "Wake resets failure history and a reordered list preserves the single new wait")
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [second, changedSSID])
            await waitForCall(service, count: 5)
            check(await service.latestRequest?.networks == [second, changedSSID], "A replaced SSID wakes the old record's wait")
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let file = directory.appendingPathComponent("cancel-search.json")
            var saved = WiFiRecoveryPreferences()
            saved.autoJoinEnabled = true; saved.powerOnWhenDisconnected = true
            saved.excludedNetworkIDs = [second.id]
            try saved.write(file)
            let bytes = try Data(contentsOf: file)
            let model = productionModel(service, clock, sleeper, preferencesURL: file)
            await waitForCall(service)
            let deadline = clock.now().addingTimeInterval(30)
            model.cancelCurrentSearch()
            check(!(await service.latestValid) && model.status == .waiting && model.searchCancelled
                  && model.canRetrySelectedNetworks, "Cancel revokes the exact token and immediately permits a manual retry")
            check(try model.autoJoinEnabled && model.powerOnWhenDisconnected && model.selectedNetworkIDs == [first.id]
                  && Data(contentsOf: file) == bytes, "Cancel never rewrites switches, exclusions or saved preference bytes")
            clock.advance(7)
            model.cancelCurrentSearch()
            model.observeRadioPower(true)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
            check(!model.canRetrySelectedNetworks && !model.searchCancelled, "Sleep masks a cancelled search and prevents a manual retry")
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID, second])
            await service.release(.joined)
            let quiet = await nextTicket(sleeper)
            check(quiet.deadline == deadline && model.searchCancelled && model.diagnosticSummary.contains("joined=0 "),
                  "Sleep, a target change and late success preserve the original thirty-second quiet period")
            for _ in 0..<8 {
                model.cancelCurrentSearch()
                model.observeRadioPower(true)
                model.applyPermissionStatus(.authorized)
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [changedSSID, second])
            }
            check(await sleeper.history() == [quiet], "Repeated notifications neither shorten nor extend a user's quiet period")
            clock.set(deadline.addingTimeInterval(-0.001))
            check(await sleeper.releaseDue() == 0, "A cancelled search never restarts early")
            clock.set(deadline)
            check(await sleeper.releaseDue() == 1, "The single automatic retry survives cancellation")
            await waitForCall(service, count: 2)
            check(await service.latestRequest?.networks == [changedSSID] && model.status == .searching && !model.searchCancelled,
                  "Automatic recovery resumes against only the latest eligible targets")
            await service.release(.notFound)
            _ = await nextTicket(sleeper)
            await model.prepareForAppMaintenance()
            check(try Data(contentsOf: file) == bytes, "Automatic recovery after cancel also leaves preferences intact")
        }
        for initialPower in [true, false] {
            let clock = ManualClock(); let gate = BlockingScan()
            let radio = FakeRadio(); radio.powered = initialPower; radio.results = [open]; radio.onScan = { gate.block() }
            let model = WiFiRecoveryController(preferencesURL: nil, service: CoreWLANRecoveryService(radio: radio),
                startAutomatically: false, requestsSystemPermission: false,
                monotonicNow: { clock.now().timeIntervalSinceReferenceDate })
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.setAutoJoinEnabled(true)
            if !initialPower {
                model.setPowerOnWhenDisconnected(true)
                model.observeRadioPower(false)
                await model.refreshOnce()
                check(model.status == .poweredOn && radio.powers == 1 && radio.scanned.isEmpty,
                      "Power-on completes before the next search even when the previous sample was off")
                clock.advance(2)
            }
            let task = Task { await model.refreshOnce() }
            await waitUntil("explicitly cancelled native-service scan") { gate.started }
            check(model.status == .searching, "A stale off sample cannot hide a running search")
            if !initialPower { model.observeRadioPower(true) }
            check(model.status == .searching, "A delayed power sample preserves a running search")
            model.cancelCurrentSearch()
            gate.resume(); await task.value
            radio.onScan = nil
            clock.advance(29)
            await model.refreshOnce()
            check(radio.scanned == [first.ssid] && radio.joins == 0 && model.searchCancelled && model.autoJoinEnabled,
                  "A cancelled blocking scan cannot associate or start a second scan during the quiet period")
            clock.advance(1)
            await model.refreshOnce()
            check(radio.joins == 1 && model.status == .joined && !model.searchCancelled,
                  "A fresh service call can associate only after the quiet period ends")
        }
        for draining in [true, false] {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service)
            model.cancelCurrentSearch()
            if !draining {
                await service.release(.notFound)
                _ = await nextTicket(sleeper)
            }
            for _ in 0..<12 { model.retrySelectedNetworks() }
            if draining {
                check(await service.count == 1, "Manual retry waits for the cancelled OS scan to drain")
                await service.release(.joined)
            }
            await waitForCall(service, count: 2)
            check(await service.validCalls(2) && !model.searchCancelled && !model.canRetrySelectedNetworks,
                  "Repeated explicit retries start exactly one fresh operation after cancel \(draining)")
            check(await sleeper.tickets().isEmpty && model.diagnosticSummary.contains("joined=0 "),
                  "Manual retry removes the quiet wait and ignores revoked results \(draining)")
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = configured(service, automatic: true, delays: [300], clock: clock, sleeper: sleeper)
            await waitForCall(service)
            model.observeRadioPower(false)
            model.observeRadioPower(true)
            check(!(await service.latestValid), "Power cycling during a scan revokes its old generation")
            await service.release(.joined)
            await waitForCall(service, count: 2)
            check(await service.validCalls(2) && model.diagnosticSummary.contains("joined=0 "),
                  "Power restoration before the cancelled scan returns starts one fresh scan without stale backoff")
            check(await sleeper.history().isEmpty, "Power restoration does not schedule a speculative five-minute wait")
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        for progress in [WiFiRecoveryResult.poweredOn, .joined, .alreadyConnected] {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            await waitForCall(service); await service.release(.notFound)
            let firstRetry = await nextTicket(sleeper)
            clock.set(firstRetry.deadline); _ = await sleeper.releaseDue(); await waitForCall(service, count: 2)
            await service.release(progress)
            let confirmation = await nextTicket(sleeper)
            check(confirmation.deadline == clock.now().addingTimeInterval(2),
                  "Radio progress permits prompt link observation: \(progress)")
            clock.set(confirmation.deadline); _ = await sleeper.releaseDue(); await waitForCall(service, count: 3)
            await service.release(.notFound)
            let freshRetry = await nextTicket(sleeper)
            check(freshRetry.deadline == clock.now().addingTimeInterval(2),
                  "Radio progress clears an older failure escalation: \(progress)")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = productionModel(service, clock, sleeper)
            for cycle in 1...48 {
                await waitForCall(service, count: cycle)
                check(await service.validCalls(cycle), "Repeated disconnection starts one valid find operation \(cycle)")
                await service.release(.joined)
                let confirmation = await nextTicket(sleeper)
                model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
                await waitUntil("reconnected retry cancellation") { await sleeper.cancelledAndEmpty(confirmation.id) }
                check(model.status == .connected && model.diagnosticSummary.contains("joined=\(cycle) "),
                      "Each successful cycle reaches connected and records its own join \(cycle)")
                model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            }
            await waitForCall(service, count: 49)
            model.setAutoJoinEnabled(false); await service.release(); await sleeper.cancelAll()
        }
        do {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = configured(service, automatic: true, delays: [120], clock: clock, sleeper: sleeper)
            await waitForCall(service)
            await service.release(.notFound)
            let oldRetry = await nextTicket(sleeper)
            model.observeRadioPower(false)
            await waitUntil("known off radio stops retry") { await sleeper.cancelledAndEmpty(oldRetry.id) }
            clock.set(oldRetry.deadline); _ = await sleeper.releaseDue()
            await model.refreshOnce()
            check(await service.count == 1 && model.status == .wifiOff && !model.canRetrySelectedNetworks,
                  "Without power consent no search can start behind an off indication")
            model.observeRadioPower(true)
            await waitForCall(service, count: 2)
            check(await sleeper.cancelledAndEmpty(oldRetry.id),
                  "Opening Wi-Fi revokes a stale long wait and starts a fresh attempt")
            let activeToken = await service.latestValid
            model.observeRadioPower(true); model.observeRadioPower(nil)
            let remainsValid = await service.latestValid
            let unchangedCount = await service.count
            check(activeToken && remainsValid && unchangedCount == 2,
                  "Repeated or unknown power observations preserve the running scan and never overlap it")
            await service.release(.notFound)
            let retry = await nextTicket(sleeper)
            model.observeRadioPower(true)
            check(await sleeper.tickets() == [retry], "Identical powered-on polls preserve the exact retry ticket")
            check(!model.diagnosticSummary.contains(first.ssid) && !model.diagnosticSummary.contains(first.id)
                  && model.diagnosticSummary.contains("attempts=2"),
                  "Find-network diagnostics expose bounded state and counters without network names or identifiers")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        do {
            let radio = FakeRadio(); radio.results = [open]
            let gate = BlockingScan(); radio.onScan = { gate.block() }
            let model = WiFiRecoveryController(preferencesURL: nil, service: CoreWLANRecoveryService(radio: radio),
                startAutomatically: false, requestsSystemPermission: false)
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.setAutoJoinEnabled(true); model.observeRadioPower(true)
            let pending = Task { await model.refreshOnce() }
            await waitUntil("power-revocation scan") { gate.started }
            radio.powered = false; model.observeRadioPower(false)
            gate.resume(); await pending.value
            check(radio.joins == 0 && radio.powers == 0,
                  "Powering off during a native-service scan revokes association without overriding power consent")
        }
        for blocked in 0..<6 {
            let clock = ManualClock(); let sleeper = ManualRetrySleeper(clock); let service = ControlledService()
            let model = configured(service, automatic: true, delays: [120], clock: clock, sleeper: sleeper)
            await waitForCall(service); await service.release(.notFound)
            let retry = await nextTicket(sleeper)
            switch blocked {
            case 0: model.setAutoJoinEnabled(false)
            case 1: model.updateContext(allowRecovery: false, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            case 2: model.updateContext(allowRecovery: true, hasPhysicalConnection: true, sleeping: false, allowedNetworks: [first])
            case 3: model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: true, allowedNetworks: [first])
            case 4: model.setNetworkSelected(first.id, selected: false)
            default: model.applyPermissionStatus(.denied)
            }
            model.observeRadioPower(false); model.observeRadioPower(true)
            await waitUntil("blocked power retry cancellation") { await sleeper.cancelledAndEmpty(retry.id) }
            clock.advance(1000)
            _ = await sleeper.releaseDue()
            check(await service.count == 1, "Radio signals cannot bypass an existing stop condition \(blocked)")
            model.setAutoJoinEnabled(false); await sleeper.cancelAll()
        }
        do {
            let service = ControlledService()
            let model = WiFiRecoveryController(preferencesURL: nil, service: service,
                startAutomatically: false, requestsSystemPermission: false, preferencesReadOnly: true)
            model.applyPermissionStatus(.authorized)
            model.updateContext(allowRecovery: true, hasPhysicalConnection: false, sleeping: false, allowedNetworks: [first])
            model.observeRadioPower(false); model.observeRadioPower(true)
            await model.refreshOnce()
            check(await service.count == 0, "Read-only radio observations never enter recovery or mutate preferences")
        }
        check(await PreviewWiFiRecoveryService().recover(request, authorization: .init()) == .notFound, "preview implementation completes without system services")
        print("Wi-Fi recovery: \(passed) assertions passed; fake radio only, no real network or credentials.")
    }
}
#endif
