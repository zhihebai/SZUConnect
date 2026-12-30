import Foundation
import Darwin
import Network

/// A name or Wi-Fi preference is local metadata. Any unexpected campus operation is counted;
/// all replies are in RAM and contain no real credentials or network addresses.
private actor PreferencesConnectionService: ConnectionService {
    struct Calls: Equatable, Sendable {
        var probes = 0
        var discoveries = 0
        var logins = 0
        var resets = 0
    }
    private var calls = Calls()
    private var queuedReports: [ConnectivityReport] = []
    func queueReports(_ reports: [ConnectivityReport]) { queuedReports = reports }
    func resetConnections() async { calls.resets += 1 }
    func probe() async -> ConnectivityReport {
        calls.probes += 1
        return queuedReports.isEmpty ? ConnectivityReport(apple: true, microsoft: true) : queuedReports.removeFirst()
    }
    func confirmedCampusArea(area: CampusArea) async -> CampusArea? {
        calls.discoveries += 1
        return .dormitory
    }
    func discoverCampus(area: CampusArea) async -> CampusDiscovery {
        calls.discoveries += 1
        return CampusDiscovery(teaching: .confirmed, dormitory: .confirmed)
    }
    func login(credentials: Credentials, area: CampusArea) async throws -> String {
        calls.logins += 1
        return "fixture-only"
    }
    func snapshot() -> Calls { calls }
}

@MainActor @main
struct NetworkPreferencesAppModelTests {
    private static var checks = 0
    private static var failures: [String] = []
    private static let date = Date(timeIntervalSince1970: 1_800_000_000)
    private static let firstID = "01234567"
    private static let secondID = "89abcdef"
    private nonisolated static let ssid = "Private-Campus-WiFi-24"
    private static let personalName = "私人宿舍网络名称-24"
    private nonisolated static let descriptor = NetworkDescriptor(kind: "wifi", raw: [
        "gw": "a4:5e:60:24:01:01", "gwip": "172.29.24.1", "net": "172.29.24.0/24"
    ])
    private static let secondDescriptor = NetworkDescriptor(kind: "wifi", raw: [
        "gw": "a4:5e:60:24:02:01", "gwip": "172.28.24.1", "net": "172.28.24.0/24"
    ])

    private struct Stores {
        let directory: URL
        var memory: URL { directory.appendingPathComponent("network-memory.json") }
        var labels: URL { directory.appendingPathComponent(NetworkLabelsStore.filename) }
        var recovery: URL { directory.appendingPathComponent("recovery.json") }
        init() throws {
            directory = FileManager.default.temporaryDirectory.appendingPathComponent("szu-network-preferences-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
        }
        func remove() { try? FileManager.default.removeItem(at: directory) }
    }

    private static func expect(_ condition: @autoclosure () throws -> Bool, _ message: String) {
        checks += 1
        do {
            if try condition() { print("PASS: \(message)") }
            else { failures.append(message); print("FAIL: \(message)") }
        } catch { failures.append("\(message): \(error)"); print("FAIL: \(message): \(error)") }
    }

    @discardableResult
    private static func seed(_ stores: Stores) throws -> Data {
        var memory = NetworkMemory(salt: "00112233445566778899aabbccddeeff")
        guard memory.remember(descriptor, area: "dormitory", proofTeaching: true, proofDormitory: true,
                              now: date.addingTimeInterval(-3_600), newID: firstID) != nil,
              memory.remember(secondDescriptor, area: "teaching", proofTeaching: true, proofDormitory: true,
                              now: date.addingTimeInterval(-7_200), newID: secondID) != nil else {
            fatalError("Invalid remembered-network fixtures")
        }
        let bytes = memory.encoded()
        try NetworkMemoryFile.write(bytes, to: stores.memory)
        return bytes
    }

    private static func seedLabels(_ stores: Stores) throws -> Data {
        var labels = NetworkLabels()
        labels.updateAutomatic(id: firstID, displayName: ssid, kind: .wifi, ssid: ssid)
        let bytes = labels.encoded()
        try bytes.write(to: stores.labels)
        return bytes
    }

    private static func model(_ stores: Stores, service: PreferencesConnectionService = PreferencesConnectionService(),
                              readOnly: Bool = false, recovery: Bool = false) -> AppModel {
        AppModel(client: service, isolated: true, readOnly: readOnly, now: { date },
                 recoveryStore: recovery ? stores.recovery : nil,
                 isolatedCredentials: Credentials(account: "fixture-account-24", password: "fixture-password-24"),
                 memoryStore: stores.memory, labelsStore: stores.labels)
    }

    private static func attach(_ model: AppModel, identity: NetworkIdentity? = NetworkIdentity(fingerprint: "fixture-identity-24"),
                               usable: Bool = true, linkActive: Bool = true,
                               descriptors: [NetworkDescriptor] = [descriptor]) {
        model.receivePath(usable: usable, interfaces: "Wi-Fi en0", identity: identity,
                          linkActive: linkActive, now: date, descriptors: descriptors,
                          physicalConnected: usable && linkActive)
    }

    private static func observe(_ model: AppModel, name: String = ssid) {
        model.observeNetworkLabel(.make(kind: .wifi, ssid: name))
    }

    private nonisolated static let wiredDescriptor = NetworkDescriptor(kind: "ethernet", raw: [
        "gw": "a4:5e:60:24:02:01", "gwip": "172.28.24.1", "net": "172.28.24.0/24"
    ])

    @discardableResult
    private static func seedDualAttachments(_ stores: Stores) throws -> Data {
        var memory = NetworkMemory(salt: "00112233445566778899aabbccddeeff")
        _ = memory.remember(descriptor, area: "dormitory", proofTeaching: true, proofDormitory: true,
                            now: date.addingTimeInterval(-3_600), newID: firstID)
        _ = memory.remember(wiredDescriptor, area: "teaching", proofTeaching: true, proofDormitory: true,
                            now: date.addingTimeInterval(-7_200), newID: secondID)
        let bytes = memory.encoded()
        try NetworkMemoryFile.write(bytes, to: stores.memory)
        return bytes
    }

    private static func dualObservation(name: String = ssid, knownEgress: Bool = true,
                                        physical: Bool = true,
                                        wifiDescriptor: NetworkDescriptor = descriptor,
                                        wifiLabel: NetworkObservedLabel? = nil) -> PathObservation {
        var snapshot = NetworkContinuitySnapshot(identity: knownEgress ? NetworkIdentity(fingerprint: "fixture-wired-egress-25") : nil,
                                                  linkActive: knownEgress)
        snapshot.hasUsablePhysicalLink = physical
        snapshot.physicalLabels = ["有线 en12", "Wi-Fi en0"]
        snapshot.descriptors = knownEgress ? [wiredDescriptor] : []
        snapshot.wifiLabelAttachments = [.init(descriptor: wifiDescriptor,
                                               label: wifiLabel ?? .make(kind: .wifi, ssid: name))]
        return PathObservation(usable: true, interfaces: "有线 en12 · Wi-Fi en0", constrained: false, continuity: snapshot)
    }

    @discardableResult
    private static func seedDuplicateMemory(_ stores: Stores) throws -> Data {
        var object = try JSONSerialization.jsonObject(with: seed(stores)) as! [String: Any]
        let records = object["records"] as! [[String: Any]]
        var duplicate = records[0]; duplicate["id"] = secondID
        object["records"] = [records[0], duplicate]
        let bytes = try JSONSerialization.data(withJSONObject: object)
        try NetworkMemoryFile.write(bytes, to: stores.memory)
        return bytes
    }

    private static func verifyAndWait(_ app: AppModel) async throws {
        app.verifyAndRememberCurrentNetwork()
        let deadline = ContinuousClock.now + .seconds(5)
        while app.busy && ContinuousClock.now < deadline { try await Task.sleep(for: .milliseconds(1)) }
        expect(!app.busy, "Offline memory verification completes within its bounded fixture deadline")
    }

    private static func verifyWiFiAfterRepair() async throws {
        let disconnected = PathObservation(usable: false, interfaces: "fixture-disconnected", constrained: false,
            continuity: NetworkContinuitySnapshot(identity: nil, linkActive: false), capturedAt: date, wifiRadioPowered: true)
        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores); _ = try seedLabels(stores)
            try Data("incomplete".utf8).write(to: stores.recovery)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service, recovery: true)
            app.setMonitoringMode(.recover)
            app.wifiRecovery.requestWiFiNamePermission()
            app.wifiRecovery.setAutoJoinEnabled(true)
            app.applyEnvironmentObservation(disconnected)
            await app.wifiRecovery.refreshOnce()
            expect(app.canRepairRecoveryJournal && app.wifiRecovery.diagnosticSummary.contains("attempts=0"),
                   "An unreadable journal keeps the radio search paused until explicit repair")
            app.resumeAutomaticRecovery(confirmation: app.recoveryConfirmation)
            await app.wifiRecovery.refreshOnce()
            expect(app.holds == [.afterRepair] && app.cooldownRemaining == 90 && app.pausedForAutomatic,
                   "The repaired checkpoint retains the full login deadline and manual confirmation")
            expect(app.wifiRecovery.selectedNetworkIDs == [firstID]
                   && app.wifiRecovery.diagnosticSummary.contains("attempts=1")
                   && app.wifiRecovery.diagnosticSummary.contains("notFound"),
                   "Repair immediately permits a simulated search for the selected Wi-Fi while disconnected")
            let calls = await service.snapshot()
            expect(calls.probes == 0 && calls.discoveries == 0 && calls.logins == 0,
                   "Radio recovery during the repair deadline starts no campus operations")
        }

        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores); _ = try seedLabels(stores)
            let gate = AsyncStream<Void>.makeStream()
            let started = AsyncStream<Void>.makeStream()
            let app = AppModel(client: PreferencesConnectionService(), isolated: true, now: { date },
                isolatedCredentials: Credentials(account: "fixture", password: "fixture"),
                memoryStore: stores.memory, labelsStore: stores.labels, credentialDeletion: {
                    started.continuation.finish()
                    for await _ in gate.stream { break }
                    throw CancellationError()
                })
            app.setMonitoringMode(.recover)
            app.wifiRecovery.requestWiFiNamePermission()
            app.wifiRecovery.setAutoJoinEnabled(true)
            attach(app)
            let task = Task { await app.deleteSavedCredentials() }
            for await _ in started.stream {}
            app.applyEnvironmentObservation(disconnected)
            await app.wifiRecovery.refreshOnce()
            expect(app.credentialsDeletionInProgress && app.wifiRecovery.diagnosticSummary.contains("attempts=0"),
                   "A disconnect during credential deletion never starts a Wi-Fi search")
            gate.continuation.finish()
            await task.value
            expect(app.credentialsDeletionFailed && app.hasSavedCredentials && app.pausedForAutomatic,
                   "Cancelled deletion keeps credentials and pauses automatic login")
        }

        // Relaunch with the deadline elapsed. The saved radio preference must still respect all other gates.
        let cases: [(name: String, holds: [AuthenticationHold], enabled: Bool, readOnly: Bool, searches: Bool)] = [
            ("repair only", [.afterRepair], true, false, true),
            ("user pause", [.afterRepair, .init(reason: .userPaused, origin: .user)], true, false, false),
            ("uncertain submission", [.afterRepair, .init(reason: .uncertain, origin: .global)], true, false, false),
            ("security stop", [.init(reason: .security, origin: .global)], true, false, false),
            ("disabled", [.afterRepair], false, false, false),
            ("read only", [.afterRepair], true, true, false)
        ]
        for entry in cases {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores); _ = try seedLabels(stores)
            try RecoveryJournal(generation: 1, holds: entry.holds, notBefore: nil, pendingSubmission: false).write(stores.recovery)
            let wifiURL = stores.directory.appendingPathComponent("wifi-recovery.json")
            var preferences = WiFiRecoveryPreferences()
            preferences.autoJoinEnabled = entry.enabled
            try preferences.write(wifiURL)
            let service = PreferencesConnectionService()
            let app = AppModel(client: service, isolated: true, readOnly: entry.readOnly, now: { date },
                recoveryStore: stores.recovery, isolatedCredentials: Credentials(account: "fixture-account-24", password: "fixture-password-24"),
                memoryStore: stores.memory, labelsStore: stores.labels, isolatedWiFiRecoveryStore: wifiURL)
            app.setMonitoringMode(.recover)
            app.wifiRecovery.applyPermissionStatus(.authorized)
            app.applyEnvironmentObservation(disconnected)
            await app.wifiRecovery.refreshOnce()
            expect(app.wifiRecovery.selectedNetworkIDs == [firstID] && app.wifiRecovery.autoJoinEnabled == entry.enabled
                   && app.wifiRecovery.diagnosticSummary.contains("attempts=\(entry.searches ? 1 : 0)"),
                   "Repaired journal respects the radio gate for \(entry.name)")
            if entry.searches {
                attach(app)
                await service.queueReports(Array(repeating: ConnectivityReport(apple: false, microsoft: false), count: 2))
                await app.runAutomaticCycle()
                await app.runAutomaticCycle()
                let calls = await service.snapshot()
                expect(app.networkAvailable && calls.probes >= 2 && calls.logins == 0 && app.needsLoginAfterRepair
                       && app.pausedForAutomatic && app.cooldownRemaining == nil,
                       "Rejoining a remembered network permits monitoring but never clears manual confirmation")
            }
        }
    }

    static func main() async throws {
        setbuf(stdout, nil)
        try await verifyWiFiAfterRepair()

        for kind in [NetworkLabelKind.ethernet, .other] {
            let stores = try Stores(); defer { stores.remove() }
            let memory = try seed(stores)
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: firstID, to: personalName)
            labels.updateAutomatic(id: firstID, displayName: "Fixture wired", kind: .ethernet)
            labels.updateAutomatic(id: secondID, displayName: "Fixture other", kind: kind, ssid: "Fixture stray SSID")
            let bytes = labels.encoded()
            try bytes.write(to: stores.labels)
            let app = model(stores)
            expect(app.wifiRecovery.allowedNetworks.map(\.id) == [firstID]
                   && app.wifiRecovery.allowedNetworks.first?.ssid == ssid
                   && app.wifiRecovery.allowedNetworks.first?.displayName == personalName,
                   "Only confirmed Wi-Fi labels become candidates, including renamed Wi-Fi after a wired observation")
            expect(try app.networkLabels == labels && Data(contentsOf: stores.labels) == bytes
                   && Data(contentsOf: stores.memory) == memory,
                   "Ignoring a stray SSID on a non-Wi-Fi label leaves both original stores intact")
        }

        // A labels sidecar is optional. Loading an older memory file must not rewrite its contents.
        do {
            let stores = try Stores(); defer { stores.remove() }
            let oldBytes = try seed(stores)
            let oldRecords = NetworkMemory.decode(oldBytes, now: date)!.records
            let app = model(stores)
            expect(app.rememberedNetworks == oldRecords && app.rememberedNetworks.count == 2,
                   "Legacy hash-only memory loads every record and proof unchanged")
            expect(!app.memoryUnreadable && !app.networkLabelsUnavailable, "Missing labels sidecar is a supported legacy state")
            expect(try Data(contentsOf: stores.memory) == oldBytes, "Loading legacy memory preserves original bytes")
            expect(!FileManager.default.fileExists(atPath: stores.labels.path), "Loading legacy memory does not invent or write network names")
            expect(app.hasUnnamedRememberedNetworks && app.networkLabels.displayName(for: firstID) == NetworkLabels.unnamed,
                   "Legacy records expose an honest unnamed state instead of numbered or guessed names")
            expect(app.wifiRecovery.allowedNetworks.isEmpty && app.wifiRecovery.selectedNetworkIDs.isEmpty,
                   "Hash-only legacy records are not implicit Wi-Fi candidates or selections")
            attach(app)
            expect(app.networkRemembered && !app.currentNetworkAuthorized && app.memoryVerdictNow == .awaitingProof,
                   "Missing names do not change memory eligibility or grant session trust")

            observe(app)
            expect(app.networkLabels.entries[firstID]?.displayName == ssid && app.networkLabels.entries[firstID]?.ssid == ssid,
                   "Reliable current network receives its observed Wi-Fi name and exact SSID")
            expect(app.networkLabels.entries[secondID] == nil, "A different remembered hash is never filled with the current network's name")
            expect(try app.rememberedNetworks == oldRecords && Data(contentsOf: stores.memory) == oldBytes,
                   "Observing a name leaves memory IDs, hashes, proofs and verification times unchanged")
            expect(app.wifiRecovery.allowedNetworks.map(\.id) == [firstID] && app.wifiRecovery.allowedNetworks.first?.ssid == ssid,
                   "Observed current Wi-Fi becomes the sole eligible candidate")
            expect(!app.wifiRecovery.autoJoinEnabled && !app.wifiRecovery.powerOnWhenDisconnected,
                   "Automatic Wi-Fi joining and power-on both default off")
            expect(app.wifiRecovery.selectedNetworkIDs == [firstID], "An explicitly remembered Wi-Fi is eligible by default without a second selection step")
            let restored = model(stores)
            expect(restored.networkLabels == app.networkLabels && restored.rememberedNetworks == oldRecords,
                   "Sidecar round trip preserves names and all old memory records")
            expect(restored.wifiRecovery.allowedNetworks.map(\.id) == [firstID], "Reload publishes Wi-Fi candidates after both stores are loaded")
        }

        // Metadata may only be attached to the one reliably identified live physical network.
        for invalidPath in ["unknown identity", "disconnected link", "unavailable path", "weak descriptor", "ambiguous physical paths"] {
            let stores = try Stores(); defer { stores.remove() }
            let bytes = try seed(stores)
            let app = model(stores)
            switch invalidPath {
            case "unknown identity": attach(app, identity: nil)
            case "disconnected link": attach(app, usable: false, linkActive: false)
            case "unavailable path": attach(app, usable: false)
            case "weak descriptor": attach(app, descriptors: [NetworkDescriptor(kind: "wifi", raw: ["gwip": "172.29.24.1"])])
            default: attach(app, descriptors: [descriptor, secondDescriptor])
            }
            observe(app)
            expect(app.networkLabels.entries.isEmpty, "Name binding is refused for \(invalidPath)")
            expect(!FileManager.default.fileExists(atPath: stores.labels.path), "No labels file is written for \(invalidPath)")
            expect(try Data(contentsOf: stores.memory) == bytes, "Memory remains intact for \(invalidPath)")
        }

        // Renaming is presentation-only even with live trust, cooldown and durable safety holds.
        do {
            let stores = try Stores(); defer { stores.remove() }
            let oldMemory = try seed(stores)
            _ = try seedLabels(stores)
            let journal = RecoveryJournal(generation: 1,
                holds: [AuthenticationHold(reason: .userPaused, origin: .user), AuthenticationHold(reason: .security, origin: .global)],
                notBefore: date.addingTimeInterval(63), pendingSubmission: false)
            let oldRecovery = try journal.encoded()
            try oldRecovery.write(to: stores.recovery)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service, recovery: true)
            attach(app)
            app.setMonitoringMode(.recover)
            app.authorizeCurrentNetwork()
            let records = app.rememberedNetworks
            let holds = app.holds
            let cooldown = app.cooldownRemaining
            let authorized = app.currentNetworkAuthorized
            let oldCalls = await service.snapshot()
            let oldEvents = app.events
            expect(authorized && !holds.isEmpty && cooldown == 63, "Rename fixture carries session trust, persistent holds and active cooldown")
            expect(app.renameRememberedNetwork(id: firstID, name: personalName), "A remembered network can be renamed")
            expect(app.networkLabels.entries[firstID]?.displayName == personalName && app.networkLabels.entries[firstID]?.manualName == true,
                   "Rename changes only its local display name and marks the explicit choice")
            expect(app.networkLabels.entries[firstID]?.ssid == ssid, "A custom display name never becomes the connection SSID")
            expect(try app.rememberedNetworks == records && Data(contentsOf: stores.memory) == oldMemory,
                   "Rename preserves memory IDs, features, proof flags, dates and file bytes")
            expect(app.currentNetworkAuthorized == authorized && app.holds == holds && app.cooldownRemaining == cooldown,
                   "Rename preserves session trust, pauses, safety holds and cooldown")
            expect(try Data(contentsOf: stores.recovery) == oldRecovery, "Rename leaves the recovery journal byte-for-byte unchanged")
            expect(app.events.map(\.message) == oldEvents.map(\.message), "Rename does not add private names to the event stream")
            let newCalls = await service.snapshot()
            expect(newCalls == oldCalls && newCalls == PreferencesConnectionService.Calls(),
                   "Rename triggers no probe, campus discovery, login or transport reset")
            expect(app.wifiRecovery.allowedNetworks.first?.displayName == personalName,
                   "The candidate display name follows a manual rename")
            attach(app)
            observe(app)
            expect(app.networkLabels.displayName(for: firstID) == personalName && app.networkLabels.entries[firstID]?.ssid == ssid,
                   "Repeated path and Wi-Fi metadata refresh preserve a manual name")
            app.observeNetworkLabel(.make(kind: .wifi))
            expect(app.networkLabels.displayName(for: firstID) == personalName && app.networkLabels.entries[firstID]?.ssid == ssid,
                   "A later unavailable SSID cannot erase a known name or connection candidate")
            expect(!app.renameRememberedNetwork(id: "fedcba98", name: "orphan-name"), "Rename rejects IDs that are not remembered")
            expect(!app.renameRememberedNetwork(id: firstID, name: " \n "), "Rename rejects a blank name without changing metadata")
            let exported = String(decoding: app.diagnosticExportData, as: UTF8.self)
            let summary = app.diagnosticSummary
            let events = app.events.map(\.message).joined(separator: "\n")
            let forbidden = [ssid, personalName, firstID, secondID, "fixture-account-24", "fixture-password-24"]
            expect(forbidden.allSatisfy { !exported.contains($0) && !summary.contains($0) && !events.contains($0) },
                   "SSID, custom names, record IDs and credentials stay out of exported diagnostics, summaries and events")
            expect((try JSONSerialization.jsonObject(with: app.diagnosticExportData)) is [String: Any],
                   "Diagnostics remain valid JSON after naming and Wi-Fi candidate publication")
        }

        // Read-only launches can display old metadata but cannot mutate or perform Wi-Fi recovery.
        for existingLabels in [false, true] {
            let stores = try Stores(); defer { stores.remove() }
            let memoryBytes = try seed(stores)
            let labelsBytes = existingLabels ? try seedLabels(stores) : nil
            let app = model(stores, readOnly: true)
            attach(app)
            let initialLabels = app.networkLabels
            observe(app, name: "Forbidden-ReadOnly-Update")
            expect(!app.renameRememberedNetwork(id: firstID, name: personalName) && app.networkLabels == initialLabels,
                   "Observe-only refuses observed and manual name mutations (existing labels: \(existingLabels))")
            app.forgetNetwork(id: firstID); app.forgetCurrentNetwork(); app.forgetAllNetworks()
            expect(app.rememberedNetworks.count == 2 && app.networkLabels == initialLabels,
                   "Observe-only refuses all record revocation APIs without changing eligibility or labels")
            expect(try Data(contentsOf: stores.memory) == memoryBytes, "Observe-only preserves legacy memory bytes")
            expect((try? Data(contentsOf: stores.labels)) == labelsBytes, "Observe-only neither creates nor rewrites the labels sidecar")
            expect(!app.wifiRecovery.autoJoinEnabled && !app.wifiRecovery.powerOnWhenDisconnected,
                   "Observe-only starts with Wi-Fi automation and power-on disabled")
            app.setMonitoringMode(.recover)
            app.wifiRecovery.setNetworkSelected(firstID, selected: true)
            app.wifiRecovery.setAutoJoinEnabled(true)
            app.wifiRecovery.setPowerOnWhenDisconnected(true)
            attach(app, identity: nil, usable: false, linkActive: false, descriptors: [])
            await app.wifiRecovery.refreshOnce()
            expect(!app.wifiRecovery.autoJoinEnabled && !app.wifiRecovery.powerOnWhenDisconnected && app.wifiRecovery.status == .disabled, "Observe-only rejects Wi-Fi setting mutations and remains unable to recover after programmatic requests")
        }

        // Each row owns one record, one local label and one Wi-Fi candidate.
        for removedID in [firstID, secondID] {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores)
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.updateAutomatic(id: secondID, displayName: "Other-Campus-WiFi-27", kind: .wifi, ssid: "Other-Campus-WiFi-27")
            try labels.encoded().write(to: stores.labels)
            let app = model(stores)
            attach(app); app.authorizeCurrentNetwork()
            let retainedID = removedID == firstID ? secondID : firstID
            let retainedLabel = app.networkLabels.entries[retainedID]
            expect(app.wifiRecovery.allowedNetworks.count == 2 && app.wifiRecovery.selectedNetworkIDs.count == 2,
                   "Single-row fixture exposes two independent selected Wi-Fi candidates")
            app.forgetNetwork(id: removedID)
            expect(app.rememberedNetworks.map(\.id) == [retainedID], "Single-row forget preserves the other memory record")
            expect(app.networkLabels.entries[removedID] == nil && app.networkLabels.entries[retainedID] == retainedLabel,
                   "Single-row forget removes only its own label and preserves the other exact SSID")
            expect(app.wifiRecovery.allowedNetworks.map(\.id) == [retainedID]
                   && app.wifiRecovery.selectedNetworkIDs == [retainedID],
                   "Single-row forget immediately removes its candidate without deselecting the other Wi-Fi")
            let diskLabels = NetworkLabels.decode(try Data(contentsOf: stores.labels))
            expect(diskLabels?.entries[removedID] == nil && diskLabels?.entries[retainedID] == retainedLabel,
                   "Single-row label pruning persists only the requested removal")
            expect(app.currentNetworkAuthorized == (removedID != firstID),
                   "Forgetting an unrelated row preserves current session trust")
        }

        // Removing a memory revokes its candidate/selection and its name while retaining other records.
        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores)
            let app = model(stores)
            attach(app); observe(app)
            app.wifiRecovery.setNetworkSelected(firstID, selected: true)
            expect(app.wifiRecovery.selectedNetworkIDs == [firstID], "Only explicit selection enables a remembered Wi-Fi candidate")
            app.forgetCurrentNetwork()
            expect(app.rememberedNetworks.map(\.id) == [secondID], "Forgetting current memory preserves the unrelated remembered record")
            expect(app.networkLabels.entries[firstID] == nil && app.wifiRecovery.allowedNetworks.isEmpty && app.wifiRecovery.selectedNetworkIDs.isEmpty,
                   "Forgetting current memory revokes its name, candidate and prior selection")
            attach(app, identity: NetworkIdentity(fingerprint: "fixture-identity-other-24"), descriptors: [secondDescriptor])
            observe(app, name: "Other-Campus-WiFi-24")
            app.wifiRecovery.setNetworkSelected(secondID, selected: true)
            expect(app.wifiRecovery.allowedNetworks.map(\.id) == [secondID], "The remaining remembered network can acquire its own candidate")
            app.forgetAllNetworks()
            expect(app.rememberedNetworks.isEmpty && app.networkLabels.entries.isEmpty && app.wifiRecovery.allowedNetworks.isEmpty
                   && app.wifiRecovery.selectedNetworkIDs.isEmpty, "Forgetting all records removes every name, candidate and selection")
            let restored = model(stores)
            expect(restored.rememberedNetworks.isEmpty && restored.networkLabels.entries.isEmpty && restored.wifiRecovery.allowedNetworks.isEmpty,
                   "Forgotten metadata and Wi-Fi candidates do not reappear after reload")
        }

        // A newer or corrupt labels file is preserved independently of usable legacy network memory.
        for original in [Data(#"{"schema":99,"labels":{"future":"preserve-me"}}"#.utf8), Data("broken-labels-preserve-24".utf8)] {
            let stores = try Stores(); defer { stores.remove() }
            let memoryBytes = try seed(stores)
            try original.write(to: stores.labels)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            attach(app)
            expect(app.networkLabelsUnavailable && !app.memoryUnreadable && app.networkRemembered && app.rememberedNetworks.count == 2,
                   "Unavailable labels disable naming without disabling existing memory eligibility")
            observe(app)
            expect(!app.renameRememberedNetwork(id: firstID, name: personalName), "Unavailable labels refuse manual rewriting")
            expect(try Data(contentsOf: stores.labels) == original, "Unknown or corrupt labels bytes survive observation and rename")
            expect(try Data(contentsOf: stores.memory) == memoryBytes, "Unavailable labels never rewrite the old memory file")
            expect(app.wifiRecovery.allowedNetworks.isEmpty && !app.wifiRecovery.autoJoinEnabled,
                   "Unreadable labels cannot supply an automatic Wi-Fi candidate")
            app.authorizeCurrentNetwork()
            expect(app.currentNetworkAuthorized, "Unavailable names still allow explicit session-only trust")
            app.forgetAllNetworks()
            expect(try app.rememberedNetworks.isEmpty && Data(contentsOf: stores.labels) == original,
                   "Memory revocation remains available and preserves unknown labels bytes")
            let calls = await service.snapshot()
            expect(calls == PreferencesConnectionService.Calls(), "Unavailable labels do not trigger any campus request")
        }

        // An attached Wi-Fi may supply its own name while Ethernet remains the sole egress.
        do {
            let stores = try Stores(); defer { stores.remove() }
            let memoryBytes = try seedDualAttachments(stores)
            var initialNames = NetworkLabels()
            initialNames.updateAutomatic(id: secondID, displayName: "Fixture Wired", kind: .ethernet)
            try initialNames.encoded().write(to: stores.labels)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            let records = app.rememberedNetworks
            let wiredName = app.networkLabels.entries[secondID]
            app.applyEnvironmentObservation(dualObservation())
            expect(app.networkLabels.entries[firstID]?.displayName == ssid && app.networkLabels.entries[firstID]?.ssid == ssid,
                   "Secondary live Wi-Fi fills its own remembered name while Ethernet is the selected egress")
            expect(app.wifiRecovery.allowedNetworks.map(\.id) == [firstID] && app.wifiRecovery.selectedNetworkIDs == [firstID],
                   "The named secondary remembered Wi-Fi is eligible without a second selection step")
            expect(app.networkLabels.entries[secondID] == wiredName, "Wi-Fi name attachment never overwrites the Ethernet label")
            expect(try app.rememberedNetworks == records && Data(contentsOf: stores.memory) == memoryBytes,
                   "Secondary name completion preserves every memory feature, proof, date and original byte")
            expect(app.memoryMatch.record == secondID && app.memoryMatch.area == "teaching" && !app.hasMultipleNetworkAttachments,
                   "Current memory authorization continues to use only the Ethernet egress descriptor")
            expect(!app.currentNetworkAuthorized && app.memoryVerdictNow == .awaitingProof,
                   "A named secondary Wi-Fi grants neither session trust nor fresh campus proof")
            let revision = app.networkRevision
            app.applyEnvironmentObservation(dualObservation(name: "Updated-Fixture-Campus-25"))
            expect(app.networkRevision == revision && app.networkLabels.entries[firstID]?.ssid == "Updated-Fixture-Campus-25",
                   "An identical core path still accepts fresh secondary SSID metadata before observation deduplication")
            expect(app.renameRememberedNetwork(id: firstID, name: personalName), "A secondary remembered Wi-Fi can retain an explicit display name")
            app.applyEnvironmentObservation(dualObservation(name: "Latest-Fixture-Campus-25"))
            expect(app.networkLabels.entries[firstID]?.displayName == personalName
                   && app.networkLabels.entries[firstID]?.manualName == true
                   && app.networkLabels.entries[firstID]?.ssid == "Latest-Fixture-Campus-25",
                   "Secondary SSID refresh updates exact connection metadata while preserving the manual display name")
            expect(try app.memoryMatch.record == secondID && !app.currentNetworkAuthorized
                   && app.networkLabels.entries[secondID] == wiredName && Data(contentsOf: stores.memory) == memoryBytes,
                   "Repeated secondary metadata cannot change the egress match, trust, wired label or memory bytes")
            let calls = await service.snapshot()
            expect(calls == PreferencesConnectionService.Calls(), "Secondary Wi-Fi name completion makes no probe, discovery, login or transport call")
            let exported = String(decoding: app.diagnosticExportData, as: UTF8.self)
            let events = app.events.map(\.message).joined(separator: "\n")
            expect([ssid, personalName, "Latest-Fixture-Campus-25"].allSatisfy { !exported.contains($0) && !events.contains($0) },
                   "Secondary names and SSIDs never enter diagnostics or event messages")
        }

        // The same naming channel is useful when egress is unknown, without lending it trust.
        do {
            let stores = try Stores(); defer { stores.remove() }
            let bytes = try seedDualAttachments(stores)
            let app = model(stores)
            app.applyEnvironmentObservation(dualObservation(knownEgress: false))
            expect(app.networkLabels.entries[firstID]?.ssid == ssid && app.networkLabels.entries[secondID] == nil,
                   "Unknown egress can name the uniquely matched physical Wi-Fi without naming an unrelated record")
            expect(app.memoryMatch.level == .none && !app.networkRemembered && !app.currentNetworkAuthorized
                   && !app.canTrustCurrentNetwork,
                   "Unknown egress with a physical Wi-Fi name remains ineligible for memory authorization and session trust")
            expect(try Data(contentsOf: stores.memory) == bytes && app.wifiRecovery.selectedNetworkIDs == [firstID],
                   "Unknown-egress name completion preserves memory bytes and only supplies a future Wi-Fi candidate")
        }

        // Invalid or protected contexts must neither create a name nor mutate existing files.
        for reason in ["read-only", "sleeping", "labels unreadable", "memory unreadable", "no physical link",
                       "weak descriptor", "wrong descriptor kind", "wrong label kind", "missing SSID", "ambiguous match"] {
            let stores = try Stores(); defer { stores.remove() }
            _ = try seedDualAttachments(stores)
            if reason == "labels unreadable" { try Data("unreadable-label-fixture-25".utf8).write(to: stores.labels) }
            if reason == "memory unreadable" { try Data("unreadable-memory-fixture-25".utf8).write(to: stores.memory) }
            if reason == "ambiguous match" {
                var object = try JSONSerialization.jsonObject(with: Data(contentsOf: stores.memory)) as! [String: Any]
                var records = object["records"] as! [[String: Any]]
                var duplicate = records.first { $0["id"] as? String == firstID }!
                duplicate["id"] = "fedcba98"
                records.append(duplicate); object["records"] = records
                try JSONSerialization.data(withJSONObject: object, options: [.sortedKeys]).write(to: stores.memory)
            }
            let memoryBefore = try Data(contentsOf: stores.memory)
            let labelsBefore = try? Data(contentsOf: stores.labels)
            let app = model(stores, readOnly: reason == "read-only")
            if reason == "sleeping" { app.setSleeping(true) }
            let weak = NetworkDescriptor(kind: "wifi", raw: ["gwip": "172.29.24.1"])
            let wrong = NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)
            let observedLabel: NetworkObservedLabel? = reason == "wrong label kind" ? .make(kind: .ethernet, serviceName: "Wrong wired label")
                : reason == "missing SSID" ? .make(kind: .wifi) : nil
            app.applyEnvironmentObservation(dualObservation(physical: reason != "no physical link",
                wifiDescriptor: reason == "weak descriptor" ? weak : reason == "wrong descriptor kind" ? wrong : descriptor,
                wifiLabel: observedLabel))
            expect(app.networkLabels.entries[firstID] == nil && app.wifiRecovery.allowedNetworks.isEmpty,
                   "Secondary Wi-Fi name binding refuses \(reason)")
            expect(try Data(contentsOf: stores.memory) == memoryBefore && (try? Data(contentsOf: stores.labels)) == labelsBefore,
                   "Secondary Wi-Fi observation preserves both files for \(reason)")
        }

        // A failed disk revocation suppresses the record for this process; late name refreshes
        // must not recreate its sidecar or candidate. The failure is a temporary path collision.
        do {
            let stores = try Stores(); defer { stores.remove() }
            let bytes = try seedDualAttachments(stores)
            let app = model(stores)
            attach(app); observe(app)
            let backup = stores.directory.appendingPathComponent("preserved-memory.json")
            try FileManager.default.moveItem(at: stores.memory, to: backup)
            try FileManager.default.createDirectory(at: stores.memory, withIntermediateDirectories: false)
            app.forgetCurrentNetwork()
            expect(app.memoryWriteFailed && app.rememberedNetworks.map(\.id) == [secondID],
                   "Failed memory removal suppresses the forgotten Wi-Fi while preserving the other record")
            try FileManager.default.removeItem(at: stores.memory)
            try FileManager.default.moveItem(at: backup, to: stores.memory)
            app.applyEnvironmentObservation(dualObservation())
            expect(app.networkLabels.entries[firstID] == nil && app.wifiRecovery.allowedNetworks.isEmpty,
                   "A late attached-Wi-Fi observation cannot restore a name or candidate suppressed by failed revocation")
            expect(try Data(contentsOf: stores.memory) == bytes && app.memoryMatch.record == secondID && !app.currentNetworkAuthorized,
                   "Suppressed secondary metadata cannot alter the preserved disk memory or the current Ethernet authority")
        }

        // Consolidating a wired record must retain the only Wi-Fi name on the redundant record.
        do {
            let stores = try Stores(); defer { stores.remove() }
            try seedDuplicateMemory(stores)
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            labels.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: secondID, to: personalName)
            expect(NetworkLabelsStore(url: stores.labels).save(labels), "Duplicate-label fixture persists isolated names")
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            let wired = NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)
            attach(app, descriptors: [wired])
            app.observeNetworkLabel(.make(kind: .ethernet, serviceName: "Fixture Wired"))
            try await verifyAndWait(app)
            expect(!app.busy && app.rememberedNetworks.map(\.id) == [firstID],
                   "Fresh fixture verification consolidates only the truly duplicate network records")
            expect(app.networkLabels.entries[firstID]?.ssid == ssid
                   && app.networkLabels.entries[firstID]?.displayName == personalName
                   && app.networkLabels.entries[firstID]?.manualName == true,
                   "Consolidation preserves the redundant record's unique SSID and manual name on its surviving identity")
            let reloaded = model(stores)
            expect(reloaded.wifiRecovery.allowedNetworks.first?.ssid == ssid,
                   "The preserved Wi-Fi candidate survives restart after wired-network consolidation")
        }

        // A name is not a connection identity: conflicting exact SSIDs must never be guessed.
        for targetAlreadyNamed in [false, true] {
            let stores = try Stores(); defer { stores.remove() }
            try seedDuplicateMemory(stores)
            var labels = NetworkLabels()
            if targetAlreadyNamed {
                labels.updateAutomatic(id: firstID, displayName: "Fixture-Target", kind: .wifi, ssid: "Fixture-Target")
            } else {
                labels.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            }
            labels.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            if !targetAlreadyNamed {
                // A third real duplicate supplies a different source SSID while the target has none.
                var object = try JSONSerialization.jsonObject(with: Data(contentsOf: stores.memory)) as! [String: Any]
                var records = object["records"] as! [[String: Any]]
                var duplicate = records[0]; duplicate["id"] = "fedcba98"
                records.append(duplicate); object["records"] = records
                try NetworkMemoryFile.write(JSONSerialization.data(withJSONObject: object), to: stores.memory)
                labels.updateAutomatic(id: "fedcba98", displayName: "Fixture-Other", kind: .wifi, ssid: "Fixture-Other")
            }
            expect(NetworkLabelsStore(url: stores.labels).save(labels), "Conflicting-SSID fixture persists original names")
            let memoryBefore = try Data(contentsOf: stores.memory), labelsBefore = try Data(contentsOf: stores.labels)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            attach(app, descriptors: [NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)])
            try await verifyAndWait(app)
            expect(try Data(contentsOf: stores.memory) == memoryBefore && Data(contentsOf: stores.labels) == labelsBefore,
                   "Distinct exact SSIDs preserve every source record and label instead of silently discarding a name")
            expect(app.memoryVerificationMessage == SharedCopy.t("memory.verification.nameConflict"),
                   "A conflicting SSID reports a name conflict rather than a false storage failure")
            let calls = await service.snapshot()
            expect(calls == PreferencesConnectionService.Calls(),
                   "A conflicting name is refused before discovery, transport reset or authentication")
        }

        do {
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: firstID, to: "Fixture Target Name")
            labels.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: secondID, to: "Fixture Source Name")
            let previous = labels
            _ = labels.preserveMergedMetadata(survivor: firstID, sources: [secondID])
            expect(labels == previous, "An existing survivor manual name and SSID take priority over source display names")
            var manuallyNamedWired = NetworkLabels()
            manuallyNamedWired.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            manuallyNamedWired.rename(id: firstID, to: "Fixture Target Name")
            manuallyNamedWired.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            manuallyNamedWired.rename(id: secondID, to: "Fixture Source Name")
            _ = manuallyNamedWired.preserveMergedMetadata(survivor: firstID, sources: [secondID])
            expect(manuallyNamedWired.entries[firstID]?.ssid == ssid
                   && manuallyNamedWired.entries[firstID]?.displayName == "Fixture Target Name"
                   && manuallyNamedWired.entries[firstID]?.manualName == true,
                   "Filling a wired survivor's unique SSID preserves its existing manual display name")

            var manualConflict = NetworkLabels()
            manualConflict.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            manualConflict.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            manualConflict.rename(id: secondID, to: "Fixture First Name")
            manualConflict.updateAutomatic(id: "fedcba98", displayName: ssid, kind: .wifi, ssid: ssid)
            manualConflict.rename(id: "fedcba98", to: "Fixture Second Name")
            _ = manualConflict.preserveMergedMetadata(survivor: firstID, sources: [secondID, "fedcba98"])
            expect(manualConflict.entries[firstID]?.ssid == ssid && manualConflict.entries[firstID]?.manualName == false
                   && manualConflict.entries[firstID]?.displayName == ssid,
                   "Conflicting manual names do not select an arbitrary title or discard a unique connection SSID")
        }

        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores)
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            labels.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: secondID, to: personalName)
            expect(NetworkLabelsStore(url: stores.labels).save(labels), "Unrelated-gateway fixture persists both names")
            let app = model(stores)
            attach(app, descriptors: [NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)])
            app.observeNetworkLabel(.make(kind: .ethernet, serviceName: "Fixture Wired"))
            try await verifyAndWait(app)
            expect(app.rememberedNetworks.count == 2 && app.networkLabels.entries[firstID]?.ssid == nil
                   && app.networkLabels.entries[secondID]?.ssid == ssid
                   && app.networkLabels.entries[secondID]?.displayName == personalName,
                   "An unrelated gateway's SSID and custom name never migrate into the current wired identity")
        }

        do {
            let stores = try Stores(); defer { stores.remove() }
            let originalMemory = try seedDuplicateMemory(stores)
            let unknownLabels = Data("fixture-unknown-label-schema-preserved".utf8)
            try unknownLabels.write(to: stores.labels)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            attach(app, descriptors: [NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)])
            try await verifyAndWait(app)
            expect(try app.networkLabelsUnavailable && app.rememberedNetworks.count == 2
                   && Data(contentsOf: stores.memory) == originalMemory && Data(contentsOf: stores.labels) == unknownLabels,
                   "Unreadable labels preserve original bytes and every duplicate memory identity instead of dropping unknown metadata")
            expect(app.networkNameError == SharedCopy.t("memory.namesUnavailable")
                   && app.memoryVerificationMessage == SharedCopy.t("memory.verification.writeFailed"),
                   "Unsafe consolidation retains the existing names-unavailable explanation")
            let calls = await service.snapshot()
            expect(calls == PreferencesConnectionService.Calls(),
                   "An unreadable sidecar blocks consolidation before discovery or any credential operation")
        }

        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores)
            let unknownLabels = Data("fixture-single-network-unknown-label-schema".utf8)
            try unknownLabels.write(to: stores.labels)
            let app = model(stores)
            attach(app, descriptors: [NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)])
            try await verifyAndWait(app)
            expect(try app.rememberedNetworks.count == 2
                   && app.memoryVerificationMessage == SharedCopy.t("memory.verification.remembered")
                   && Data(contentsOf: stores.labels) == unknownLabels,
                   "Unreadable names do not block ordinary verification that removes no memory identity")
        }

        for failedStore in ["labels", "memory"] {
            let stores = try Stores(); defer { stores.remove() }
            let originalMemory = try seedDuplicateMemory(stores)
            var labels = NetworkLabels()
            labels.updateAutomatic(id: firstID, displayName: "Fixture Wired", kind: .ethernet)
            labels.updateAutomatic(id: secondID, displayName: ssid, kind: .wifi, ssid: ssid)
            labels.rename(id: secondID, to: personalName)
            expect(NetworkLabelsStore(url: stores.labels).save(labels), "Retry fixture persists original source metadata")
            let app = model(stores)
            attach(app, descriptors: [NetworkDescriptor(kind: "ethernet", raw: descriptor.raw)])
            app.observeNetworkLabel(.make(kind: .ethernet, serviceName: "Fixture Wired"))
            let sourceBefore = app.networkLabels.entries[secondID]
            let blocked = failedStore == "labels" ? stores.labels : stores.memory
            let backup = stores.directory.appendingPathComponent("fixture-original-\(failedStore).json")
            try FileManager.default.moveItem(at: blocked, to: backup)
            try FileManager.default.createDirectory(at: blocked, withIntermediateDirectories: false)
            try await verifyAndWait(app)
            let retainedMemory = try Data(contentsOf: failedStore == "memory" ? backup : stores.memory)
            expect(retainedMemory == originalMemory && app.rememberedNetworks.count == 2
                   && app.networkLabels.entries[secondID] == sourceBefore,
                   "Failed \(failedStore) write preserves original memory records and the only source metadata")
            expect(app.memoryVerificationMessage == SharedCopy.t("memory.verification.writeFailed"),
                   "Failed \(failedStore) persistence reports failure without pretending consolidation succeeded")
            if failedStore == "memory" {
                let persistedLabels = NetworkLabelsStore(url: stores.labels).load()
                if case .loaded(let loaded) = persistedLabels {
                    expect(loaded.entries[firstID]?.ssid == ssid && loaded.entries[secondID] == sourceBefore,
                           "Before deleting any memory record, both source and survivor metadata are already durable")
                } else { expect(false, "Preflight survivor metadata must remain readable after memory failure") }
            }
            try FileManager.default.removeItem(at: blocked)
            try FileManager.default.moveItem(at: backup, to: blocked)
            try await verifyAndWait(app)
            expect(app.rememberedNetworks.map(\.id) == [firstID] && app.networkLabels.entries[firstID]?.ssid == ssid
                   && app.networkLabels.entries[firstID]?.displayName == personalName,
                   "A corrected \(failedStore) path can retry consolidation without losing its Wi-Fi metadata")
            let reloaded = model(stores)
            expect(reloaded.wifiRecovery.allowedNetworks.map(\.ssid) == [ssid],
                   "Successful \(failedStore) retry preserves its sole Wi-Fi candidate after restart")
        }

        // A satisfied physical NWPath can predate IPv4 metadata or carry only
        // IPv6. Only the typed path evidence may suppress an otherwise valid search.
        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores); _ = try seedLabels(stores)
            let service = PreferencesConnectionService()
            let app = model(stores, service: service)
            app.setMonitoringMode(.recover)
            app.wifiRecovery.requestWiFiNamePermission()
            app.wifiRecovery.setAutoJoinEnabled(true)
            func observation(_ types: [NWInterface.InterfaceType], status: NWPath.Status = .satisfied,
                             expensive: Bool = false, ipv4: Bool = false) -> PathObservation {
                var continuity = NetworkContinuitySnapshot(identity: nil, linkActive: false)
                continuity.requiresPhysicalBinding = true
                continuity.tunnel = types.contains(.other)
                continuity.hasUsablePhysicalLink = ipv4
                let physical = PathObservation.usesPhysicalPath(status, uses: types.contains)
                // Keep the display name identical even for a fully virtual route.
                // A usable system tunnel without physical evidence must not prevent a search.
                return PathObservation(usable: status == .satisfied, interfaces: "Wi-Fi en0", constrained: expensive,
                    continuity: continuity, capturedAt: date, wifiRadioPowered: true, hasSatisfiedPhysicalPath: physical)
            }
            let attached: [(String, [NWInterface.InterfaceType], Bool)] = [
                ("Wi-Fi without IPv4", [.wifi], false), ("Ethernet without IPv4", [.wiredEthernet], false),
                ("hotspot", [.wifi], true), ("VPN over Wi-Fi", [.other, .wifi], false),
                ("VPN over Ethernet", [.other, .wiredEthernet], false)
            ]
            for (name, types, expensive) in attached {
                let sample = observation(types, expensive: expensive)
                app.applyEnvironmentObservation(sample)
                app.applyEnvironmentObservation(sample)
                await app.wifiRecovery.refreshOnce()
                expect(sample.hasSatisfiedPhysicalPath && app.wifiRecovery.status == .connected
                       && app.wifiRecovery.diagnosticSummary.contains("attempts=0"),
                       "\(name) prevents a Wi-Fi search even without an IPv4 route or identity")
                expect(!app.physicalNetworkIdentified && !app.currentNetworkAuthorized && !app.networkRemembered,
                       "\(name) alone cannot grant identity, authorization or memory")
            }
            let ipv6Only = NetworkServiceSnapshot(values: [
                "State:/Network/Service/fixture/IPv6": ["InterfaceName": "en0", "Addresses": ["2001:db8::24"], "Router": "2001:db8::1"],
                "State:/Network/Interface/en0/Link": ["Active": true]
            ])
            app.applyEnvironmentObservation(observation([.other, .wifi], ipv4: !ipv6Only.entries.isEmpty))
            await app.wifiRecovery.refreshOnce()
            expect(ipv6Only.entries.isEmpty && app.wifiRecovery.hasExistingConnection
                   && app.wifiRecovery.diagnosticSummary.contains("attempts=0"),
                   "A VPN over IPv6-only Wi-Fi has no IPv4 service but still prevents association")
            // Only the typed path bit changes. The previous poll must not become sticky.
            app.applyEnvironmentObservation(observation([.other]))
            await app.wifiRecovery.refreshOnce()
            expect(app.systemPathAvailable && !app.wifiRecovery.hasExistingConnection && app.wifiRecovery.status == .waiting,
                   "A usable pure TUN with the same displayed name re-enables Wi-Fi search")
            expect(app.wifiRecovery.diagnosticSummary.contains("attempts=1") && app.wifiRecovery.diagnosticSummary.contains("notFound"),
                   "A usable pure TUN actually runs the simulated Wi-Fi search")
            app.applyEnvironmentObservation(observation([.other], ipv4: true))
            expect(app.wifiRecovery.status == .connected,
                   "Independent live IPv4 evidence still blocks a search when the VPN hides its physical interface")
            app.applyEnvironmentObservation(observation([.other, .wifi]))
            expect(app.wifiRecovery.status == .connected, "A live Wi-Fi path remains protected when IPv4 metadata disappears")
            for status in [NWPath.Status.requiresConnection, .unsatisfied] {
                app.applyEnvironmentObservation(observation([.wifi], status: status))
                expect(!app.wifiRecovery.hasExistingConnection && app.wifiRecovery.status == .waiting,
                       "A remembered Wi-Fi interface on a \(status) path cannot suppress recovery")
            }
            await app.wifiRecovery.refreshOnce()
            expect(app.wifiRecovery.diagnosticSummary.contains("attempts=2") && app.wifiRecovery.diagnosticSummary.contains("notFound"),
                   "A subsequent disconnection makes the isolated Wi-Fi search runnable again")
            let calls = await service.snapshot()
            expect(calls == PreferencesConnectionService.Calls(), "Observing the physical path never requests campus authentication")
        }

        do {
            let stores = try Stores(); defer { stores.remove() }
            try seed(stores); _ = try seedLabels(stores)
            let service = PreferencesConnectionService()
            let app = AppModel(client: service, isolated: true, now: { date },
                isolatedCredentials: Credentials(account: "fixture-account-24", password: "fixture-password-24"),
                memoryStore: stores.memory, labelsStore: stores.labels, verificationSleep: { _ in })
            app.setMonitoringMode(.recover)
            app.wifiRecovery.requestWiFiNamePermission()
            app.wifiRecovery.setAutoJoinEnabled(true)
            let absent = NetworkContinuitySnapshot(identity: nil, linkActive: false)
            app.applyEnvironmentObservation(PathObservation(usable: false, interfaces: "fixture-disconnected", constrained: false,
                continuity: absent, capturedAt: date, wifiRadioPowered: false))
            expect(app.wifiRecovery.status == .wifiOff && !app.wifiRecovery.allowedNetworks.isEmpty,
                   "An identified disconnection retains its known targets and explains that Wi-Fi power is off")
            app.applyEnvironmentObservation(PathObservation(usable: false, interfaces: "fixture-disconnected", constrained: false,
                continuity: absent, capturedAt: date, wifiRadioPowered: true))
            expect(app.wifiRecovery.status == .waiting && app.wifiRecovery.diagnosticSummary.contains("power=true"),
                   "A radio power change is delivered even when the disconnected path itself is unchanged")
            await app.wifiRecovery.refreshOnce()
            expect(app.wifiRecovery.diagnosticSummary.contains("attempts=1")
                   && app.wifiRecovery.diagnosticSummary.contains("notFound"),
                   "The real model permits a fake find-network attempt while all physical links are absent")
            let beforeLink = await service.snapshot()
            expect(beforeLink.logins == 0 && beforeLink.discoveries == 0 && beforeLink.probes == 0,
                   "Finding a physical Wi-Fi never submits credentials or starts a campus request before a usable link")
            var present = NetworkContinuitySnapshot(identity: NetworkIdentity(fingerprint: "fixture-rejoined-network"), linkActive: true)
            present.hasUsablePhysicalLink = true; present.descriptors = [descriptor]
            present.label = .make(kind: .wifi, ssid: ssid)
            app.applyEnvironmentObservation(PathObservation(usable: true, interfaces: "fixture-rejoined-wifi", constrained: false,
                continuity: present, capturedAt: date, wifiRadioPowered: true))
            expect(app.wifiRecovery.status == .connected && app.networkAvailable,
                   "The arrived physical path stops Wi-Fi recovery and enables the normal connection pipeline")
            await service.queueReports([ConnectivityReport(apple: false, microsoft: false),
                                        ConnectivityReport(apple: false, microsoft: false),
                                        ConnectivityReport(apple: true, microsoft: true)])
            for _ in 0..<3 {
                await app.runAutomaticCycle()
                if (await service.snapshot()).logins > 0 { break }
            }
            let afterLink = await service.snapshot()
            expect(afterLink.logins == 1 && app.isOnline,
                   "After physical reconnection a remembered network completes one simulated campus login and confirmation")
            let summary = app.diagnosticSummary
            expect(summary.contains("wifiRecovery state=") && !summary.contains(ssid) && !summary.contains(firstID),
                   "The model exports find-network state without Wi-Fi names or memory identifiers")
        }

        if failures.isEmpty { print("PASS NetworkPreferencesAppModelTests: \(checks) checks") }
        else { print("FAIL NetworkPreferencesAppModelTests: \(failures.count) / \(checks) checks"); exit(1) }
    }
}
