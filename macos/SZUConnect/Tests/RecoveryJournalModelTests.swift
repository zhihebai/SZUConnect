import Foundation

private actor JournalService: ConnectionService {
    private var reports: [ConnectivityReport] = []
    private var discovery = CampusDiscovery(teaching: .confirmed, dormitory: .unconfirmed)
    private var reply = LoginAttempt.success("fixture-server-acknowledgement-must-not-be-persisted")
    private var attempts = 0
    private var pauseAttempt = false
    private var waiting: CheckedContinuation<Void, Never>?

    func configure(reports: [ConnectivityReport] = [], discovery: CampusDiscovery? = nil,
                   reply: LoginAttempt? = nil, pauseAttempt: Bool = false) {
        self.reports = reports
        if let discovery { self.discovery = discovery }
        if let reply { self.reply = reply }
        self.pauseAttempt = pauseAttempt
    }
    func count() -> Int { attempts }
    func isWaiting() -> Bool { waiting != nil }
    func release() {
        guard let continuation = waiting else { fatalError("No fake submission to release") }
        waiting = nil
        continuation.resume()
    }
    func probe() async -> ConnectivityReport {
        reports.isEmpty ? ConnectivityReport(apple: false, microsoft: false) : reports.removeFirst()
    }
    func discoverCampus(area: CampusArea) async -> CampusDiscovery { discovery }
    func attemptLogin(credentials: Credentials, area: CampusArea) async -> LoginAttempt {
        precondition(area != .automatic)
        attempts += 1
        let result = reply
        if pauseAttempt {
            pauseAttempt = false
            await withCheckedContinuation { waiting = $0 }
        }
        return result
    }
    func confirmedCampusArea(area: CampusArea) async -> CampusArea? {
        fatalError("Expected staged discovery")
    }
    func login(credentials: Credentials, area: CampusArea) async throws -> String {
        fatalError("Expected classified attempt")
    }
}

@MainActor private final class JournalClock {
    var date = Date(timeIntervalSince1970: 1_800_000_000)
    func advance(_ interval: TimeInterval) { date.addTimeInterval(interval) }
}

@main @MainActor
struct RecoveryJournalModelTests {
    private static var passed = 0
    private static let offline = ConnectivityReport(apple: false, microsoft: false)
    private static let online = ConnectivityReport(appleResult: .init(state: .success, elapsed: 0),
        microsoftResult: .init(state: .success, elapsed: 0), mode: .complete)
    private static let credentials = Credentials(account: "fixture-journal-account", password: "fixture-journal-password")
    private static let fingerprint = "fixture-private-network-fingerprint"

    private static func check(_ condition: Bool, _ description: String) {
        guard condition else { fatalError("FAIL: \(description)") }
        passed += 1
        print("PASS: \(description)")
    }
    private static func waitUntil(_ description: String, _ predicate: @MainActor () async -> Bool) async throws {
        let deadline = ContinuousClock.now.advanced(by: .seconds(4))
        while ContinuousClock.now < deadline {
            if await predicate() { return }
            try await Task.sleep(for: .milliseconds(1))
        }
        fatalError("Timed out waiting for \(description)")
    }
    private static func model(store: URL, clock: JournalClock, area: CampusArea = .teaching,
                              saved: Credentials? = nil, readOnly: Bool = false) -> (AppModel, JournalService) {
        let service = JournalService()
        let model = AppModel(client: service, isolated: true, readOnly: readOnly,
                             now: { clock.date }, recoveryStore: store, isolatedCredentials: saved ?? credentials)
        model.area = area
        model.setMonitoringMode(.recover)
        model.receivePath(usable: true, interfaces: "offline-fixture",
                          identity: NetworkIdentity(fingerprint: fingerprint), now: clock.date)
        return (model, service)
    }
    private static func finishManual(_ model: AppModel) async throws {
        try await waitUntil("manual completion") { !model.busy }
    }
    private static func store(_ root: URL, _ name: String) throws -> URL {
        let folder = root.appendingPathComponent(name, isDirectory: true)
        try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: false,
                                                attributes: [.posixPermissions: 0o700])
        return folder.appendingPathComponent("recovery.json")
    }
    private static func read(_ url: URL, _ clock: JournalClock) throws -> RecoveryJournal {
        guard let journal = try RecoveryJournal.read(url, now: clock.date) else { fatalError("Missing recovery journal") }
        return journal
    }
    private static func checkPrivate(_ url: URL) throws {
        let data = try Data(contentsOf: url)
        let text = String(decoding: data, as: UTF8.self)
        for value in [credentials.account, credentials.password, fingerprint,
                      "fixture-server-acknowledgement-must-not-be-persisted"] {
            check(!text.contains(value), "Journal excludes private fixture value: \(value)")
        }
        let attributes = try FileManager.default.attributesOfItem(atPath: url.path)
        check((attributes[.posixPermissions] as? NSNumber)?.intValue == 0o600,
              "Recovery file is readable and writable only by its owner")
    }

    static func main() async throws {
        setbuf(stdout, nil)
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("szu-journal-model-\(UUID().uuidString)", isDirectory: true)
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: false, attributes: [.posixPermissions: 0o700])
        defer { try? FileManager.default.removeItem(at: root) }

        do {
            let clock = JournalClock()
            let value = RecoveryJournal(generation: 1, holds: [], notBefore: clock.date.addingTimeInterval(42), pendingSubmission: false)
            check(value == value, "Unchanged recovery state compares equal without serialization")
            var changed = value; changed.generation += 1
            check(value != changed, "A changed credential generation requires a new durable checkpoint")
            changed = value; changed.notBefore = clock.date.addingTimeInterval(43)
            check(value != changed, "A changed submission deadline requires a new durable checkpoint")
            check(value != RecoveryJournal(generation: 1, holds: [], notBefore: value.notBefore, pendingSubmission: true),
                  "An unresolved submission marker cannot be skipped as unchanged state")
        }

        do {
            let url = try store(root, "unchanged-pending-retry")
            let clock = JournalClock()
            let (model, service) = model(store: url, clock: clock)
            await service.configure(reply: LoginAttempt(outcome: .uncertain))
            model.connect(); try await finishManual(model)
            let durable = try read(url, clock)
            check(await service.count() == 1 && durable.holds.contains { $0.reason == .uncertain },
                  "The fake initial submission leaves a durable uncertain marker")
            check(durable == RecoveryJournal(generation: durable.generation, holds: durable.holds,
                notBefore: durable.notBefore, pendingSubmission: true),
                  "A same-clock explicit retry can have identical durable marker bytes")
            try FileManager.default.removeItem(at: url)
            try FileManager.default.createDirectory(at: url, withIntermediateDirectories: false)
            model.connect(); try await finishManual(model)
            check(await service.count() == 1,
                  "Every explicit retry must durably checkpoint its marker even when its state is unchanged")
            check(model.pausedForAutomatic && model.holds.contains { $0.reason == .security },
                  "A failed unchanged checkpoint retains a visible security pause")
            try FileManager.default.removeItem(at: url)
            model.resumeAutomaticRecovery()
            check(try read(url, clock).holds.isEmpty,
                  "Restoring storage and explicitly resuming rewrites a usable checkpoint after a failed write")
            await service.configure(reports: [offline, online], reply: .success("fixture retry accepted"))
            model.connect(); try await finishManual(model)
            check(await service.count() == 2 && model.isOnline,
                  "A later explicit retry succeeds once after its checkpoint is writable again")
        }

        do {
            let url = try store(root, "user-pause")
            let clock = JournalClock()
            let (first, _) = model(store: url, clock: clock)
            first.authorizeCurrentNetwork()
            first.pauseAutomaticRecovery()
            let (restarted, service) = model(store: url, clock: clock)
            check(restarted.holds.contains { $0.reason == .userPaused }, "Explicit user pause survives model recreation")
            check(restarted.pausedForAutomatic && restarted.monitoringMode == .recover && restarted.autoReconnect,
                  "Restored user pause is independent of the recover preference")
            check(!restarted.currentNetworkAuthorized, "Network trust does not cross a process boundary")
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(await service.count() == 0, "Restored user pause blocks background credential submission")
            try checkPrivate(url)
        }

        do {
            let url = try store(root, "password-rejection")
            let clock = JournalClock()
            let (first, service) = model(store: url, clock: clock)
            first.password = "fixture-changed-saved-password"
            first.saveCredentials()
            let saved = Credentials(account: credentials.account, password: first.password)
            await service.configure(reply: LoginAttempt(outcome: .rejected, rejection: .password, error: .rejected))
            first.connect(); try await finishManual(first)
            let before = try read(url, clock)
            check(before.generation > 1, "Saving changed credentials increments the durable generation")
            check(before.holds.count == 1 && before.holds.first?.rejection == "password", "Explicit password rejection is persisted")
            let (restarted, replacement) = model(store: url, clock: clock, saved: saved)
            check(restarted.holds == first.holds && restarted.pausedForAutomatic,
                  "Saved-account password hold applies after recreation with the same generation")
            check(try read(url, clock).generation == before.generation, "Model recreation keeps the stored credential generation")
            clock.advance(100)
            await replacement.configure(reports: [online, offline, offline])
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(await replacement.count() == 0 && restarted.pausedForAutomatic,
                  "Restored password hold survives public connectivity and cooldown expiry")
            let text = String(decoding: try Data(contentsOf: url), as: UTF8.self)
            check(!text.contains(saved.password), "Changed saved password is excluded from recovery storage")
        }

        do {
            let url = try store(root, "ephemeral-candidate")
            let clock = JournalClock()
            let (first, service) = model(store: url, clock: clock, area: .automatic)
            await service.configure(reply: LoginAttempt(outcome: .rejected, rejection: .areaMismatch, error: .rejected))
            first.connect(); try await finishManual(first)
            check(first.holds.count == 1 && first.holds.first?.epoch != nil, "Current-network rejection creates an in-session candidate hold")
            check(try read(url, clock).holds.isEmpty, "Current-network candidate hold is omitted from the durable journal")
            let (restarted, _) = model(store: url, clock: clock, area: .automatic)
            check(restarted.holds.isEmpty && !restarted.pausedForAutomatic,
                  "A new session does not inherit stale network-specific candidate rejection")
            check(restarted.cooldownRemaining == 90, "Dropping a network candidate hold still preserves the submission deadline")
        }

        do {
            let url = try store(root, "accepted-cooldown")
            let clock = JournalClock()
            let (first, service) = model(store: url, clock: clock)
            first.connect(); try await finishManual(first)
            check(await service.count() == 1 && first.lastAttemptOutcome == .success, "Fixture submission is accepted before simulated restart")
            check(first.lastLoginObservation == .finished(clock.date, .success) && first.campusServiceCheckedAt == nil,
                  "Pinned manual login records its own result without fabricating a discovery time")
            clock.advance(20)
            first.receivePath(usable: false, interfaces: "", identity: nil, now: clock.date)
            check(first.lastLoginObservation == nil && first.campusServiceCheckedAt == nil,
                  "A disconnect invalidates both detail rows")
            let (restarted, replacement) = model(store: url, clock: clock)
            check(restarted.cooldownRemaining == 70, "Recreated model restores the remaining 90-second deadline")
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(await replacement.count() == 0, "Restart cannot bypass accepted-submission cooldown")
            restarted.resumeAutomaticRecovery()
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(await replacement.count() == 0 && restarted.cooldownRemaining == 70,
                  "Explicit recovery resume also cannot bypass the restored deadline")
            clock.advance(70)
            await replacement.configure(reports: [offline, online])
            await restarted.runAutomaticCycle()
            check(await replacement.count() == 1 && restarted.isOnline, "A fresh round can recover when the restored deadline expires")
            check(restarted.campusServiceCheckedAt == clock.date && restarted.lastLoginObservation == .finished(clock.date, .success),
                  "Automatic discovery and login record independent results")
            restarted.receivePath(usable: false, interfaces: "", identity: nil, now: clock.date)
            check(restarted.campusServiceCheckedAt == nil && restarted.lastLoginObservation == nil, "Path changes clear both observations")
            try checkPrivate(url)
        }

        do {
            let url = try store(root, "pending-submission")
            let clock = JournalClock()
            let (first, service) = model(store: url, clock: clock)
            await service.configure(pauseAttempt: true)
            await first.runAutomaticCycle()
            let background = Task { await first.runAutomaticCycle() }
            try await waitUntil("pending fake submission") { await service.isWaiting() }
            let beforeReply = try read(url, clock)
            check(beforeReply.holds.contains { $0.reason == .uncertain }, "Pending uncertain marker reaches disk before authentication await returns")
            check(beforeReply.notBefore == clock.date.addingTimeInterval(90), "Pending marker includes the submission cooldown")
            let (restarted, replacement) = model(store: url, clock: clock)
            check(restarted.pausedForAutomatic && restarted.holds.contains { $0.reason == .uncertain },
                  "Restart during an unresolved submission safely restores uncertainty")
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(await replacement.count() == 0, "Unresolved prior submission is not automatically duplicated")
            // Invalidate the old owner before releasing it. A terminated process could not commit this result.
            first.cancelCurrentOperation()
            check(first.holds.contains { $0.reason == .uncertain } && restarted.holds.contains { $0.reason == .uncertain },
                  "Cancelled unresolved submission has the same uncertainty before and after restart")
            check(first.cooldownRemaining == restarted.cooldownRemaining,
                  "Cancelled unresolved submission keeps the same cooldown before and after restart")
            await service.release()
            await background.value
            await replacement.configure(reports: [online])
            await restarted.runAutomaticCycle()
            check(restarted.isOnline && !restarted.pausedForAutomatic,
                  "Read-only positive connectivity settles restored uncertainty")
            check(try read(url, clock).holds.isEmpty && restarted.cooldownRemaining == 90,
                  "Settling uncertainty persists its release while keeping the cooldown")
        }

        do {
            let url = try store(root, "damaged-journal")
            let damaged = Data("{ damaged original recovery record".utf8)
            try damaged.write(to: url)
            let clock = JournalClock()
            let (restarted, service) = model(store: url, clock: clock)
            check(restarted.pausedForAutomatic && restarted.holds.contains { $0.reason == .security },
                  "Damaged journal enters a safe security pause")
            check(restarted.hasModalError && restarted.errorMessage == SharedCopy.t("error.recoveryJournalUnreadable"),
                  "The original damaged-journal warning retains the recovery instructions")
            restarted.errorMessage = nil
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(!restarted.hasModalError && restarted.pausedForAutomatic,
                  "Dismissed corruption does not open another alert on each check or release the pause")
            check(await service.count() == 0, "Damaged journal cannot cause automatic authentication")
            check(try Data(contentsOf: url) == damaged, "Loading and checking preserve the damaged file byte for byte")
            let before = try FileManager.default.contentsOfDirectory(at: url.deletingLastPathComponent(), includingPropertiesForKeys: nil)
            check(before.count == 1, "Damaged file is not silently replaced or quarantined before user action")
            restarted.resumeAutomaticRecovery()
            check(restarted.pausedForAutomatic && restarted.recoveryJournalBlocked,
                  "An ordinary resume cannot replace a damaged file without explicit repair consent")
            restarted.resumeAutomaticRecovery(confirmation: restarted.recoveryConfirmation)
            let after = try FileManager.default.contentsOfDirectory(at: url.deletingLastPathComponent(), includingPropertiesForKeys: nil)
            let backups = after.filter { $0.lastPathComponent != url.lastPathComponent }
            check(backups.count == 1, "Explicit recovery preserves exactly one damaged backup")
            check(try Data(contentsOf: backups[0]) == damaged, "Quarantined damaged backup is byte-identical to the original")
            check(try read(url, clock).holds == [.afterRepair] && restarted.pausedForAutomatic,
                  "Repair replaces the unreadable journal with a durable manual confirmation")
            check(restarted.cooldownRemaining == 90 && restarted.needsLoginAfterRepair, "Repair starts a fresh deadline")
            clock.advance(89)
            let (next, login) = model(store: url, clock: clock)
            next.resumeAutomaticRecovery()
            next.setAutomaticLogin(false, keepChecking: true)
            next.setAutomaticLogin(true, keepChecking: true)
            next.connect(); try await finishManual(next)
            check(await login.count() == 0 && next.cooldownRemaining == 1 && next.recoveryConfirmation == nil,
                  "Restart, toggling and manual login cannot bypass the deadline")
            clock.advance(1)
            await login.configure(reports: [online, ConnectivityReport(apple: true, microsoft: false), offline, offline])
            next.connect(); try await finishManual(next)
            next.connect(); try await finishManual(next)
            await next.runAutomaticCycle(); await next.runAutomaticCycle()
            check(await login.count() == 0 && next.pausedForAutomatic,
                  "A working link, one missed probe or two automatic failures never authorize a submission")
            next.password = "unsaved-fixture"
            next.connect(); try await finishManual(next)
            check(await login.count() == 0 && next.needsLoginAfterRepair, "No draft login after repair")
            next.password = credentials.password
            await login.configure(discovery: CampusDiscovery(teaching: .unconfirmed, dormitory: .unconfirmed))
            next.connect(); try await finishManual(next)
            check(await login.count() == 0 && next.needsLoginAfterRepair, "Even a pinned area needs fresh proof")
            await login.configure(reports: [offline, online], discovery: CampusDiscovery(teaching: .confirmed, dormitory: .unconfirmed))
            next.connect(); try await finishManual(next)
            check(await login.count() == 1 && next.isOnline && !next.pausedForAutomatic && next.cooldownRemaining == 90,
                  "One successful saved manual login releases the repair hold and keeps its deadline")
            check(try read(url, clock).holds.isEmpty, "The release persists")
        }

        do {
            let url = try store(root, "new-format")
            let bytes = Data(#"{"schema":2,"unknown":"future"}"#.utf8)
            try bytes.write(to: url)
            let (app, _) = model(store: url, clock: JournalClock())
            check(app.recoveryJournalBlocked && !app.canRepairRecoveryJournal && app.recoveryConfirmation == nil,
                  "Unknown schema must not be replaced as a corrupt file")
            app.resumeAutomaticRecovery()
            check(try Data(contentsOf: url) == bytes, "Unknown schema remains unchanged")

            let deep = String(repeating: "[", count: 600) + "0" + String(repeating: "]", count: 600)
            for (i, record) in [#"{"schema":2,"x":\#(deep)}"#, #"{"x":\#(deep),"sche\u006da":2}"#,
                                #"{"schema":2,"x":1e999}"#, #"{"schema":true}"#, #"{"schema":"1"}"#].enumerated() {
                let original = Data(record.utf8)
                let path = try store(root, "unrecognized-version-\(i)")
                try original.write(to: path)
                let (next, _) = model(store: path, clock: JournalClock())
                check(next.recoveryJournalBlocked && next.recoveryConfirmation == nil && !next.canRepairRecoveryJournal,
                      "An unsupported version cannot be inferred from a decoder failure")
                next.resumeAutomaticRecovery()
                check(try Data(contentsOf: path) == original, "Unrecognized versions stay intact")
            }
            check(RecoveryJournal.canRebuild(Data(#"{"schema":1,"holds":false}"#.utf8)),
                  "A recognizable damaged current record can still be backed up and repaired")
        }

        for outcome in [LoginOutcome.invalidCredentials, .uncertain, .security] {
            let url = try store(root, "repair-failure-" + outcome.rawValue)
            let clock = JournalClock()
            try RecoveryJournal(generation: 1, holds: [.afterRepair], notBefore: nil, pendingSubmission: false).write(url)
            let (app, service) = model(store: url, clock: clock)
            await service.configure(reply: LoginAttempt(outcome: outcome))
            app.connect(); try await finishManual(app)
            check(await service.count() == 1 && app.pausedForAutomatic, "Failed repair login keeps protection")
            if outcome == .security {
                check(!app.needsLoginAfterRepair && app.automaticPause?.reason == .security, "A real security hold takes priority")
            } else {
                clock.advance(91)
                app.resumeAutomaticRecovery()
                app.connect(); try await finishManual(app)
                check(await service.count() == 1 && app.needsLoginAfterRepair, "A rejected or uncertain login cannot be repeated")
                if outcome == .invalidCredentials {
                    check(app.saveCredentials() && !app.repairLoginAvailable, "An identical save keeps the refusal")
                    app.password = "changed-fixture"
                    check(app.saveCredentials() && app.needsLoginAfterRepair && app.repairLoginAvailable,
                          "Correction permits manual verification only")
                } else {
                    await service.configure(reports: [online])
                    app.checkCompletelyOnce(); try await finishManual(app)
                    check(app.needsLoginAfterRepair && app.holds == [.afterRepair],
                          "Complete connectivity settles only the uncertain attempt")
                }
            }
        }

        do {
            let url = try store(root, "repair-busy-file")
            let damaged = Data("incomplete".utf8)
            try damaged.write(to: url)
            let (app, service) = model(store: url, clock: JournalClock())
            let original = try FileHandle(forReadingFrom: url)
            defer { try? original.close() }
            check(flock(original.fileDescriptor, LOCK_EX | LOCK_NB) == 0, "Simulated concurrent repair owns the file")
            app.resumeAutomaticRecovery(confirmation: app.recoveryConfirmation)
            check(try Data(contentsOf: url) == damaged && app.recoveryJournalBlocked, "Never replace a locked original")
            check(await service.count() == 0, "No submission on a busy record")
        }

        do {
            let url = try store(root, "repair-during-monitoring")
            let clock = JournalClock()
            let damaged = Data("broken checkpoint".utf8)
            try damaged.write(to: url)
            let service = JournalService()
            let tick = AsyncStream<Void>.makeStream()
            let app = AppModel(client: service, isolated: true, now: { clock.date },
                recoveryStore: url, isolatedCredentials: credentials, runAutomaticLoopInIsolation: true,
                loopSleep: { _ in
                    for await _ in tick.stream { return }
                    throw CancellationError()
                })
            app.setMonitoringMode(.recover)
            app.receivePath(usable: true, interfaces: "fixture", identity: NetworkIdentity(fingerprint: fingerprint))
            app.errorMessage = nil
            guard let due = app.nextCheckAt, let consent = app.recoveryConfirmation, consent.repairsJournal else {
                fatalError("Expected scheduled monitoring and a damaged record")
            }
            // Another process restored a valid checkpoint while the confirmation was open.
            let restored = RecoveryJournal(generation: 4, holds: [AuthenticationHold(reason: .userPaused, origin: .user)],
                notBefore: nil, pendingSubmission: false)
            try restored.write(url)
            clock.advance(1)
            app.resumeAutomaticRecovery(confirmation: consent)
            check(app.nextCheckAt == due && app.pausedForAutomatic && app.recoveryJournalBlocked && app.hasModalError,
                  "A failed repair keeps the original monitoring deadline and pause")
            check(try read(url, clock) == restored, "Repair must not overwrite an intervening user pause")
            let protected = RecoveryJournal(generation: 1, holds: [AuthenticationHold(reason: .security, origin: .global)],
                notBefore: nil, pendingSubmission: false)
            try protected.write(url)
            guard let retry = app.recoveryConfirmation else { fatalError("Expected a fresh repair confirmation") }
            app.resumeAutomaticRecovery(confirmation: retry)
            check(try read(url, clock) == protected,
                  "A second approval cannot clear a genuine security stop installed after the damage")
            try damaged.write(to: url)
            app.resumeAutomaticRecovery(confirmation: retry)
            check(try Data(contentsOf: url) == damaged, "Failed repair consumes its stale confirmation")
            tick.continuation.yield()
            try await waitUntil("scheduled check after failed repair") { app.lastCheckedAt != nil && !app.busy }
            check(app.nextCheckAt != nil && app.pausedForAutomatic, "Failed repair still allows scheduled connection checks")
            check(await service.count() == 0, "The failed repair never submits credentials")
            check(await app.prepareForAppMaintenance(), "The running monitor can still be stopped normally")
            tick.continuation.finish()
        }

        do {
            let url = try store(root, "non-regular-journal")
            try FileManager.default.createDirectory(at: url, withIntermediateDirectories: false)
            let (app, _) = model(store: url, clock: JournalClock())
            check(app.recoveryJournalBlocked && !app.canRepairRecoveryJournal && app.recoveryConfirmation == nil,
                  "An inaccessible or non-regular file is not a malformed record the panel may replace")
            let oversized = try store(root, "oversized-journal")
            let bytes = Data(repeating: 0x41, count: 65_538)
            try bytes.write(to: oversized)
            let (blocked, _) = model(store: oversized, clock: JournalClock())
            check(blocked.pausedForAutomatic && blocked.recoveryConfirmation == nil && !blocked.canRepairRecoveryJournal,
                  "A bounded read cannot authorize replacing a file larger than the journal limit")
            check(try Data(contentsOf: oversized) == bytes, "Oversized journal stays intact")
        }

        do {
            let folder = try store(root, "history-failures").deletingLastPathComponent()
            let events = folder.appendingPathComponent("events.json")
            let health = folder.appendingPathComponent("health.json")
            let clock = JournalClock(), service = JournalService()
            let app = AppModel(client: service, isolated: true, now: { clock.date },
                               isolatedCredentials: credentials, recordStoreDirectory: folder)
            app.area = .teaching
            app.setMonitoringMode(.recover)
            app.receivePath(usable: true, interfaces: "offline-fixture",
                            identity: NetworkIdentity(fingerprint: fingerprint), now: clock.date)
            let files = FileManager.default
            func block(_ url: URL) throws {
                if files.fileExists(atPath: url.path) { try files.removeItem(at: url) }
                try files.createDirectory(at: url, withIntermediateDirectories: false)
            }
            func sample() async throws {
                clock.advance(301) // Force a new event beyond the five-minute history filter.
                await service.configure(reports: [offline])
                app.checkConnection()
                try await finishManual(app)
            }
            try block(health)
            try await sample()
            check(app.hasModalError && app.errorMessage?.contains(SharedCopy.t("records.health.title")) == true,
                  "The first failed health write identifies the affected record")
            app.errorMessage = nil
            try await sample()
            check(!app.hasModalError, "A successful event write cannot rearm the health warning")
            app.errorMessage = "Fixture action error"
            try block(events)
            try await sample()
            check(app.errorMessage == "Fixture action error", "An unrelated action error keeps priority")
            app.errorMessage = nil
            check(app.hasModalError && app.errorMessage?.contains(SharedCopy.t("records.activities")) == true,
                  "A new event failure remains visible after the action error is dismissed")
            app.errorMessage = nil
            try await sample()
            check(!app.hasModalError, "Neither continuing failure reopens a dismissed alert")
            for url in [health, events] {
                try files.removeItem(at: url)
                try await sample()
                check(!app.hasModalError && files.fileExists(atPath: url.path),
                      "Repairing a single history file does not revive the other alert")
                try block(url)
                try await sample()
                check(app.hasModalError, "A fresh failure after a successful write is reported again")
                app.errorMessage = nil
            }
            check(await service.count() == 0 && !app.pausedForAutomatic,
                  "History-only failures neither submit credentials nor impose a login hold")
            try files.removeItem(at: health)
            try files.removeItem(at: events)
            try await sample()
            try block(health)
            try block(events)
            try block(folder.appendingPathComponent("recovery.json"))
            clock.advance(301)
            app.connect(); try await finishManual(app)
            let alert = app.errorMessage ?? ""
            check(app.hasModalError && alert.contains(SharedCopy.t("records.activities"))
                  && alert.contains(SharedCopy.t("records.health.title"))
                  && alert.components(separatedBy: SharedCopy.t("error.writeFailed")).count == 2,
                  "Simultaneous history failures identify both stores and share one warning")
            app.errorMessage = nil
            try await sample()
            check(!app.hasModalError && app.errorMessage == app.recoveryWriteMessage
                  && app.recoveryWritePending && app.pausedForAutomatic,
                  "Dismissing history failures leaves an independent journal pause visible inline")
            check(await service.count() == 0, "History alerts cannot bypass the required submission marker")
        }

        do {
            let url = try store(root, "read-only-restore")
            let clock = JournalClock()
            let (first, _) = model(store: url, clock: clock)
            first.pauseAutomaticRecovery()
            let (restarted, service) = model(store: url, clock: clock, readOnly: true)
            restarted.resumeAutomaticRecovery()
            restarted.authorizeCurrentNetwork()
            restarted.connect(); try await finishManual(restarted)
            await restarted.runAutomaticCycle(); await restarted.runAutomaticCycle()
            check(restarted.sessionReadOnly && restarted.pausedForAutomatic && !restarted.currentNetworkAuthorized,
                  "Read-only restart cannot resume a saved pause or grant network trust")
            check(await service.count() == 0, "Read-only manual and automatic paths never submit saved credentials")
        }

        do {
            let url = try store(root, "write-failure")
            let clock = JournalClock()
            let (model, service) = model(store: url, clock: clock)
            // Make the already-loaded file path unwritable even when tests run with elevated privileges.
            try FileManager.default.removeItem(at: url)
            try FileManager.default.createDirectory(at: url, withIntermediateDirectories: false)
            model.connect(); try await finishManual(model)
            check(await service.count() == 0, "Failed pending-marker write prevents even explicit manual submission")
            check(model.pausedForAutomatic && model.holds.contains { $0.reason == .security },
                  "Journal write failure safely pauses further authentication")
            check(model.errorMessage != nil, "Journal write failure is visible to the user")
            await model.runAutomaticCycle(); await model.runAutomaticCycle()
            check(await service.count() == 0, "Write failure cannot be bypassed by the background path")
            check(model.recoveryWritePending && !model.hasModalError && model.cooldownRemaining == nil,
                  "Failed checkpoint shows an inline pause without inventing a cooldown")
            check(!model.recoveryJournalBlocked && !model.canRepairRecoveryJournal,
                  "Transient write errors do not offer replacement of a valid journal")
            check(model.lastLoginObservation == .notSubmitted(clock.date), "Unsent credentials cannot appear as a login")
            try FileManager.default.removeItem(at: url)
            await service.configure(reports: [online])
            await model.runAutomaticCycle()
            let restored = try read(url, clock)
            check(!model.recoveryWritePending && !model.pausedForAutomatic && model.errorMessage == nil,
                  "A normal online check clears the temporary disk pause without user intervention")
            check(restored.holds.isEmpty && restored.notBefore == nil, "No phantom uncertainty or persisted storage hold")
            check(await service.count() == 0, "Checkpoint repair never replays the previous login")
            await service.configure(reports: [offline, offline, online, online])
            await model.runAutomaticCycle()
            await model.runAutomaticCycle()
            check(await service.count() == 1, "A later outage can again start exactly one automatic login")
        }

        do {
            let url = try store(root, "pause-during-failure")
            let clock = JournalClock()
            let (model, service) = model(store: url, clock: clock)
            try FileManager.default.removeItem(at: url)
            let other = root.appendingPathComponent("unrelated")
            try Data([1, 2, 3]).write(to: other)
            try FileManager.default.createSymbolicLink(at: url, withDestinationURL: other)
            model.pauseAutomaticRecovery()
            check(model.recoveryWritePending && model.pausedForAutomatic, "Unexpected symlinks cannot receive a journal")
            check(try Data(contentsOf: other) == Data([1, 2, 3]), "Unrelated target is untouched")
            try FileManager.default.removeItem(at: url)
            await model.runAutomaticCycle()
            check(!model.recoveryWritePending && model.pausedForAutomatic, "Repair retains an independent user pause")
            check(try read(url, clock).holds.map(\.reason) == [.userPaused], "Only the real pause survives restart")
            check(await service.count() == 0, "A retained pause forbids submissions")
        }

        print("\(passed) recovery-journal AppModel assertions passed; temporary files only, no network or Keychain.")
    }
}
