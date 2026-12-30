#if os(macOS)
import Foundation
import Combine
import AppKit
import CoreWLAN
import CoreLocation
import SystemConfiguration
import CryptoKit
import Darwin

/// Local display metadata only. A remembered SSID never grants campus authentication trust.
struct WiFiRecoveryNetwork: Identifiable, Equatable, Sendable {
    let id: String
    let ssid: String
    let displayName: String
    /// Wall time from the remembered network. Never extended by a scan or an association.
    let validThrough: TimeInterval

    func isCurrent(at date: Date) -> Bool {
        validThrough.isFinite && validThrough >= date.timeIntervalSince1970
    }

    var ssidDigest: String { NetworkHex.string(SHA256.hash(data: Data(ssid.utf8))) }
    var isValid: Bool {
        !id.isEmpty && id.utf8.count <= 128 && (1...32).contains(ssid.utf8.count)
            && !ssid.unicodeScalars.contains(where: CharacterSet.controlCharacters.contains)
    }
}

enum WiFiNamePermission: Equatable { case notRequested, authorized, denied }
enum WiFiRecoverySetupIssue: Equatable {
    case unreadable, permissionRequired, noKnownNetworks, noSelection
}
enum WiFiRecoveryStatus: Equatable {
    case disabled, paused, connected, noKnownNetworks, noSelection, searching, waiting, wifiOff
    case poweredOn, joined, systemConnectionRequired, permissionRequired, unavailable, connectionUnclear, failed
}

/// Cancellation remains visible while a synchronous CoreWLAN scan is blocking its background queue.
final class WiFiRecoveryAuthorization: @unchecked Sendable {
    private let lock = NSLock()
    private var valid = true
    var isValid: Bool { lock.lock(); defer { lock.unlock() }; return valid }
    func invalidate() { lock.lock(); valid = false; lock.unlock() }
}

struct WiFiRecoveryRequest: Sendable {
    let networks: [WiFiRecoveryNetwork]
    let allowPowerOn: Bool
}

enum WiFiRecoveryResult: Equatable, Sendable {
    case cancelled, alreadyConnected, notFound, wifiOff, poweredOn, joined
    case systemConnectionRequired, permissionRequired, noSelection, unavailable, connectionUnclear, radioBusy, failed
}

struct WiFiRecoveryFailure: Equatable, Sendable {
    enum Stage: String, Sendable { case power, scan, association }
    enum Domain: String, Sendable { case coreWLAN, posix, cocoa, other }
    let stage: Stage
    let domain: Domain
    let code: Int?

    init(stage: Stage, error: Error) {
        self.stage = stage
        let native = error as NSError
        switch native.domain {
        case CWErrorDomain: domain = .coreWLAN
        case NSPOSIXErrorDomain: domain = .posix
        case NSCocoaErrorDomain: domain = .cocoa
        default: domain = .other
        }
        code = (-65_535...65_535).contains(native.code) ? native.code : nil
    }
    var summary: String { "\(stage.rawValue)/\(domain.rawValue)/\(code.map(String.init) ?? "unknown")" }
}

struct WiFiRecoveryAttempt: Sendable {
    let result: WiFiRecoveryResult
    var scans = 0
    var associations = 0
    var cachedTargets = 0
    var failures: [WiFiRecoveryFailure] = []
}

protocol WiFiRecoveryServicing: Sendable {
    func retainProtection(for selected: [WiFiRecoveryNetwork])
    func recover(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryResult
    func recoverAttempt(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryAttempt
}

extension WiFiRecoveryServicing {
    func retainProtection(for selected: [WiFiRecoveryNetwork]) {}

    func recoverAttempt(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryAttempt {
        WiFiRecoveryAttempt(result: await recover(request, authorization: authorization))
    }
}

/// Deliberately has no CoreWLAN, location, keychain, or system-network calls.
struct PreviewWiFiRecoveryService: WiFiRecoveryServicing {
    func recover(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryResult {
        authorization.isValid ? .notFound : .cancelled
    }
}

struct WiFiRecoveryPreferences: Codable, Equatable {
    struct Selection: Codable, Equatable {
        let id: String
        let ssidDigest: String
    }
    var schemaVersion = 1
    var autoJoinEnabled = false
    var powerOnWhenDisconnected = false
    // Kept only to migrate the former explicit allowlist without broadening an existing choice.
    var selections: [Selection] = []
    // nil means a legacy file awaiting its first complete nonempty remembered-network context.
    var excludedNetworkIDs: [String]? = []

    init() {}

    private enum CodingKeys: String, CodingKey {
        case schemaVersion, autoJoinEnabled, powerOnWhenDisconnected, selections, excludedNetworkIDs
    }
    init(from decoder: Decoder) throws {
        let values = try decoder.container(keyedBy: CodingKeys.self)
        schemaVersion = try values.decode(Int.self, forKey: .schemaVersion)
        autoJoinEnabled = try values.decode(Bool.self, forKey: .autoJoinEnabled)
        powerOnWhenDisconnected = try values.decode(Bool.self, forKey: .powerOnWhenDisconnected)
        selections = try values.decode([Selection].self, forKey: .selections)
        excludedNetworkIDs = try values.decodeIfPresent([String].self, forKey: .excludedNetworkIDs)
    }

    func validate() throws {
        let excluded = excludedNetworkIDs ?? []
        guard schemaVersion == 1, selections.count <= 8, Set(selections.map(\.id)).count == selections.count,
              selections.allSatisfy({ !$0.id.isEmpty && $0.id.utf8.count <= 128 && $0.ssidDigest.count == 64
                  && $0.ssidDigest.allSatisfy({ $0.isHexDigit && !$0.isUppercase }) }),
              excluded.count <= 64, Set(excluded).count == excluded.count,
              excluded.allSatisfy({ !$0.isEmpty && $0.utf8.count <= 128
                  && $0 == $0.trimmingCharacters(in: .whitespacesAndNewlines)
                  && !$0.unicodeScalars.contains(where: CharacterSet.controlCharacters.contains) })
        else { throw CocoaError(.coderReadCorrupt) }
    }
    static func read(_ url: URL) throws -> Self {
        guard FileManager.default.fileExists(atPath: url.path) else { return Self() }
        let handle = try FileHandle(forReadingFrom: url); defer { try? handle.close() }
        let data = try handle.read(upToCount: 16_385) ?? Data()
        guard data.count <= 16_384 else { throw CocoaError(.fileReadTooLarge) }
        let value = try JSONDecoder().decode(Self.self, from: data)
        try value.validate()
        return value
    }
    func write(_ url: URL) throws {
        try validate()
        let encoder = JSONEncoder(); encoder.outputFormatting = [.sortedKeys]
        let data = try encoder.encode(self)
        let directory = url.deletingLastPathComponent()
        try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true,
                                                attributes: [.posixPermissions: 0o700])
        let temporary = directory.appendingPathComponent(".wifi-recovery-\(UUID().uuidString).tmp")
        defer { try? FileManager.default.removeItem(at: temporary) }
        try data.write(to: temporary, options: [.atomic, .completeFileProtection])
        try FileManager.default.setAttributes([.posixPermissions: 0o600], ofItemAtPath: temporary.path)
        guard rename(temporary.path, url.path) == 0 else {
            throw POSIXError(POSIXErrorCode(rawValue: errno) ?? .EIO)
        }
    }
}

@MainActor
final class WiFiRecoveryController: NSObject, ObservableObject, CLLocationManagerDelegate {
    @Published private(set) var autoJoinEnabled = false
    @Published private(set) var powerOnWhenDisconnected = false
    @Published private(set) var selectedNetworkIDs: Set<String> = []
    @Published private(set) var allowedNetworks: [WiFiRecoveryNetwork] = []
    @Published private(set) var status: WiFiRecoveryStatus = .disabled
    @Published private(set) var preferencesUnreadable = false
    @Published private(set) var errorMessage: String?
    @Published private(set) var permissionStatus: WiFiNamePermission = .notRequested
    var onWiFiNamePermissionChanged: (() -> Void)?

    private let preferencesURL: URL?
    private let service: any WiFiRecoveryServicing
    private let startAutomatically: Bool
    private let requestsSystemPermission: Bool
    private let preferencesReadOnly: Bool
    private let retryDelays: [TimeInterval]
    private let protectedRetryDelays: [TimeInterval]
    // Backoff measures elapsed time. A wall clock correction must not stall or trigger a scan.
    private let now: () -> Date
    private let monotonicNow: () -> TimeInterval
    private let retrySleep: @Sendable (TimeInterval) async throws -> Void
    private var preferences = WiFiRecoveryPreferences()
    private var allowRecovery = false
    private var hasPhysicalConnection = true
    private var sleeping = false
    private var authorization: WiFiRecoveryAuthorization?
    private var operation: Task<Void, Never>?
    private var operationID: UUID?
    private var operationRunning = false
    private var manualSearchID: UUID?
    private var radioPowered: Bool?
    private var attemptCount = 0
    private var joinedCount = 0
    private var lastScanCount = 0
    private var lastAssociationCount = 0
    private var lastCachedTargetCount = 0
    private var recentNativeFailures: [WiFiRecoveryFailure] = []
    private var recentResults: [String] = []
    // A busy radio cannot tell us whether a target is in range. Keep the two
    // retry sequences independent, but retain all failures for protected waits.
    private struct RetryHistory {
        var busy = 0
        var target = 0
        var total = 0
    }
    private var retries = RetryHistory()
    private var incompletePowerChecks = 0
    private var nextAttempt = -TimeInterval.infinity
    private var protectedRetryStatus: WiFiRecoveryStatus?
    @Published private var cancelledSearchDeadline: TimeInterval?
    private var locationManager: CLLocationManager?
    private var permissionActivationObserver: NSObjectProtocol?
    private var permissionInteractionPending = false
    private var isMaintaining = false

    init(preferencesURL: URL?, service: any WiFiRecoveryServicing = CoreWLANRecoveryService(),
         startAutomatically: Bool = true, requestsSystemPermission: Bool = true, preferencesReadOnly: Bool = false,
         retryDelays: [TimeInterval] = [2, 5, 10, 20, 30, 60, 120, 300],
         protectedRetryDelays: [TimeInterval] = [15, 30, 60, 120, 300],
         now: @escaping () -> Date = Date.init,
         monotonicNow: @escaping () -> TimeInterval = { ProcessInfo.processInfo.systemUptime },
         retrySleep: @escaping @Sendable (TimeInterval) async throws -> Void = {
             try await Task.sleep(for: .seconds($0))
         }) {
        self.preferencesURL = preferencesURL
        self.service = service
        self.startAutomatically = startAutomatically
        self.requestsSystemPermission = requestsSystemPermission
        self.preferencesReadOnly = preferencesReadOnly
        self.retryDelays = retryDelays.isEmpty ? [300] : retryDelays.map { max(0.01, $0) }
        self.protectedRetryDelays = protectedRetryDelays.isEmpty ? [300] : protectedRetryDelays.map { max(0.01, $0) }
        self.now = now
        self.monotonicNow = monotonicNow
        self.retrySleep = retrySleep
        super.init()
        if requestsSystemPermission {
            // Retain a main-thread delegate so System Settings changes remain observable.
            // Creating the manager only reads authorization; it never requests it or starts location updates.
            let manager = CLLocationManager()
            permissionStatus = Self.permission(from: manager.authorizationStatus)
            locationManager = manager
            manager.delegate = self
        }
        if let preferencesURL {
            do { preferences = try WiFiRecoveryPreferences.read(preferencesURL) }
            catch { preferencesUnreadable = true }
        }
        publishPreferences()
        updateIdleStatus()
    }

    deinit {
        authorization?.invalidate(); operation?.cancel()
        if let permissionActivationObserver { NotificationCenter.default.removeObserver(permissionActivationObserver) }
    }

    /// Do not leave an association, permission callback or preference writer alive
    /// while uninstall is removing the application's own data.
    func prepareForAppMaintenance() async {
        isMaintaining = true
        allowRecovery = false
        let pending = operation
        invalidate()
        operationID = nil
        operation = nil
        if let permissionActivationObserver { NotificationCenter.default.removeObserver(permissionActivationObserver) }
        permissionActivationObserver = nil
        permissionInteractionPending = false
        locationManager?.delegate = nil
        onWiFiNamePermissionChanged = nil
        status = .paused
        await pending?.value
    }

    func updateContext(allowRecovery: Bool, hasPhysicalConnection: Bool, sleeping: Bool,
                       allowedNetworks: [WiFiRecoveryNetwork]) {
        guard !isMaintaining else { return }
        var seen: Set<String> = []
        let date = now()
        let networks = Array(allowedNetworks.filter {
            $0.isValid && $0.isCurrent(at: date) && seen.insert($0.id).inserted
        }.prefix(8))
        let contextChanged = self.allowRecovery != allowRecovery || self.hasPhysicalConnection != hasPhysicalConnection
            || self.sleeping != sleeping
        // SSIDs are byte sequences. Swift String equality would coalesce distinct
        // Unicode encodings. A display rename or reorder must not restart recovery.
        let previousNetworks = self.allowedNetworks
        func previousTarget(_ network: WiFiRecoveryNetwork) -> WiFiRecoveryNetwork? {
            previousNetworks.first { $0.id == network.id && $0.ssid.utf8.elementsEqual(network.ssid.utf8) }
        }
        if !contextChanged && previousNetworks.count == networks.count && networks.allSatisfy({ network in
            guard let previous = previousTarget(network) else { return false }
            return previous.validThrough <= network.validThrough
        }) {
            if self.allowedNetworks != networks { self.allowedNetworks = networks }
            return
        }
        let wasRecoverable = mayRecover
        let previousSelections = selectedNetworkIDs
        // Revoke first, before any persistence work or UI publication.
        invalidate()
        self.allowRecovery = allowRecovery
        self.hasPhysicalConnection = hasPhysicalConnection
        self.sleeping = sleeping
        self.allowedNetworks = networks
        migrateLegacySelectionsIfNeeded()
        publishPreferences()
        if mayRecover && (!wasRecoverable || networks.contains(where: { network in
            selectedNetworkIDs.contains(network.id) && (!previousSelections.contains(network.id) || previousTarget(network) == nil)
        })) { resetBackoff() }
        updateIdleStatus()
        scheduleIfNeeded()
    }

    func setAutoJoinEnabled(_ enabled: Bool) {
        guard !isMaintaining else { return }
        guard !preferencesReadOnly, autoJoinEnabled != enabled else { return }
        invalidate()
        var updated = preferences; updated.autoJoinEnabled = enabled
        save(updated, revoking: !enabled)
    }

    func setPowerOnWhenDisconnected(_ enabled: Bool) {
        guard !isMaintaining else { return }
        guard !preferencesReadOnly, powerOnWhenDisconnected != enabled else { return }
        invalidate()
        var updated = preferences; updated.powerOnWhenDisconnected = enabled
        save(updated, revoking: !enabled)
    }

    func setNetworkSelected(_ id: String, selected: Bool) {
        guard !isMaintaining else { return }
        guard !preferencesReadOnly, allowedNetworks.contains(where: { $0.id == id }) else { return }
        guard selectedNetworkIDs.contains(id) != selected else { return }
        invalidate()
        var updated = preferences
        var excluded = Set(updated.excludedNetworkIDs ?? [])
        if selected { excluded.remove(id) }
        else {
            // Never silently discard an older opt-out to make room for a new one.
            guard excluded.count < 64 else {
                updated.autoJoinEnabled = false
                save(updated, revoking: true)
                errorMessage = SharedCopy.t("wifiRecovery.saveFailed")
                return
            }
            excluded.insert(id)
        }
        updated.excludedNetworkIDs = excluded.sorted()
        updated.selections = []
        save(updated, revoking: !selected)
    }

    /// Persist opt-outs before network memory can replace any of these record IDs.
    func preserveExclusionsBeforeMerging(_ ids: [String]) -> Bool {
        guard !isMaintaining else { return false }
        let group = Set(ids)
        guard group.count > 1 else { return true }
        guard !preferencesReadOnly, !preferencesUnreadable, existingFileIsReadable() else {
            invalidate(); updateIdleStatus()
            return false
        }
        migrateLegacySelectionsIfNeeded()
        guard let previous = preferences.excludedNetworkIDs else {
            if preferences.selections.isEmpty { return true }
            // Without names, a legacy allowlist cannot yet be matched to exact SSIDs.
            invalidate()
            preferences.autoJoinEnabled = false
            publishPreferences(); updateIdleStatus()
            errorMessage = SharedCopy.t("wifiRecovery.saveFailed")
            return false
        }
        let excluded = Set(previous)
        guard !excluded.isDisjoint(with: group) else { return true }
        invalidate()
        var updated = preferences
        let combined = excluded.union(group)
        guard combined.count <= 64 else {
            updated.autoJoinEnabled = false
            save(updated, revoking: true)
            errorMessage = SharedCopy.t("wifiRecovery.saveFailed")
            return false
        }
        updated.excludedNetworkIDs = combined.sorted()
        updated.selections = []
        return save(updated, revoking: true)
    }

    private func migrateLegacySelectionsIfNeeded() {
        guard !isMaintaining else { return }
        guard preferences.excludedNetworkIDs == nil, !allowedNetworks.isEmpty else { return }
        let legacy = preferences.selections
        preferences.excludedNetworkIDs = legacy.isEmpty ? [] : allowedNetworks.compactMap { network in
            legacy.contains(where: { $0.id == network.id && $0.ssidDigest == network.ssidDigest }) ? nil : network.id
        }.sorted()
        preferences.selections = []
        // Keep this conservative choice for the run if writing fails; never overwrite damaged data.
        persistCurrentPreferences()
    }

    @discardableResult
    private func save(_ updated: WiFiRecoveryPreferences, revoking: Bool) -> Bool {
        guard !isMaintaining else { return false }
        let wasRecoverable = mayRecover
        let previousSelections = selectedNetworkIDs
        let previouslyAllowedPowerOn = powerOnWhenDisconnected
        guard !preferencesUnreadable, existingFileIsReadable() else {
            errorMessage = SharedCopy.t("wifiRecovery.unreadable")
            updateIdleStatus(); return false
        }
        var saved = true
        do {
            if let preferencesURL { try updated.write(preferencesURL) }
            preferences = updated
            errorMessage = nil
        } catch {
            if revoking { preferences = updated }
            errorMessage = SharedCopy.t("wifiRecovery.saveFailed")
            saved = false
        }
        publishPreferences()
        if mayRecover && (!wasRecoverable || !selectedNetworkIDs.subtracting(previousSelections).isEmpty
            || (!previouslyAllowedPowerOn && powerOnWhenDisconnected)) { resetBackoff() }
        updateIdleStatus(); scheduleIfNeeded()
        return saved
    }

    private func persistCurrentPreferences() {
        guard !isMaintaining else { return }
        guard !preferencesReadOnly, !preferencesUnreadable, existingFileIsReadable() else { return }
        do {
            if let preferencesURL { try preferences.write(preferencesURL) }
            errorMessage = nil
        } catch { errorMessage = SharedCopy.t("wifiRecovery.revokeSaveFailed") }
    }

    private func existingFileIsReadable() -> Bool {
        guard let preferencesURL else { return true }
        do { _ = try WiFiRecoveryPreferences.read(preferencesURL); return true }
        catch {
            // A file damaged or replaced after launch must not be silently overwritten.
            preferencesUnreadable = true
            errorMessage = SharedCopy.t("wifiRecovery.unreadable")
            publishPreferences()
            return false
        }
    }

    private func publishPreferences() {
        autoJoinEnabled = !preferencesUnreadable && preferences.autoJoinEnabled
        powerOnWhenDisconnected = !preferencesUnreadable && preferences.powerOnWhenDisconnected
        if let excluded = preferences.excludedNetworkIDs {
            selectedNetworkIDs = Set(allowedNetworks.map(\.id)).subtracting(excluded)
        } else {
            selectedNetworkIDs = Set(preferences.selections.compactMap { selection in
                allowedNetworks.contains(where: { $0.id == selection.id && $0.ssidDigest == selection.ssidDigest }) ? selection.id : nil
            })
        }
        // A pause or a permission-only power check is not a change of selection.
        service.retainProtection(for: allowedNetworks.filter { selectedNetworkIDs.contains($0.id) })
    }

    var setupIssue: WiFiRecoverySetupIssue? {
        if preferencesUnreadable { return .unreadable }
        if permissionStatus != .authorized { return .permissionRequired }
        if allowedNetworks.isEmpty { return .noKnownNetworks }
        if selectedNetworkIDs.isEmpty { return .noSelection }
        return nil
    }
    /// Current connectivity and optional setup readiness are independent presentation facts.
    var hasExistingConnection: Bool { hasPhysicalConnection && !sleeping }
    /// A real power transition can make an old missing-network deadline obsolete.
    /// Identical polls preserve backoff; a running scan keeps its ownership.
    func observeRadioPower(_ powered: Bool?) {
        guard !isMaintaining, !preferencesReadOnly, let powered, radioPowered != powered else { return }
        let firstObservation = radioPowered == nil
        radioPowered = powered
        noteResult(powered ? "powerOn" : "powerOff")
        guard mayRecover else {
            if !powered { invalidate() }
            updateIdleStatus()
            return
        }
        // A power-on notification during the manual warm-up belongs to this
        // request. A real power-off must still revoke it.
        if manualSearchID != nil && powered { return }
        if firstObservation && powered && protectedRetryStatus != nil && status != .wifiOff { return }
        if operationRunning && powered && authorization?.isValid == true { return }
        // If power returned while a revoked scan was draining, its provisional
        // deadline is obsolete. finishScheduled still serializes the replacement.
        resetBackoff()
        invalidate()
        updateIdleStatus()
        scheduleIfNeeded()
    }

    /// Fixed state names and bounded counters only; never includes SSIDs or errors.
    var diagnosticSummary: String {
        let interval = nextAttempt - monotonicNow()
        let remaining = interval.isFinite ? Int(max(0, min(300, interval)).rounded(.up)) : 0
        let stage = operation == nil ? "idle" : operationRunning ? "radio" : "waiting"
        return "wifiRecovery state=\(status) enabled=\(autoJoinEnabled) allowed=\(allowRecovery) physical=\(hasPhysicalConnection) sleeping=\(sleeping) permission=\(permissionStatus) selected=\(selectedNetworkIDs.count) power=\(radioPowered.map(String.init) ?? "unknown") stage=\(stage) attempts=\(attemptCount) joined=\(joinedCount) scans=\(lastScanCount) associations=\(lastAssociationCount) cachedTargets=\(lastCachedTargetCount) retrySeconds=\(remaining) recent=\(recentResults.joined(separator: ",")) nativeFailures=\(recentNativeFailures.map(\.summary).joined(separator: ","))"
    }

    private func noteResult(_ result: String) {
        recentResults.append(result)
        if recentResults.count > 8 { recentResults.removeFirst(recentResults.count - 8) }
    }
    /// Eligibility applies to the radio only. Login can be suspended while a
    /// disconnected machine is still allowed to rejoin an approved open network.
    var canOfferSearch: Bool {
        !isMaintaining && !preferencesReadOnly && !preferencesUnreadable && allowRecovery && !hasPhysicalConnection && !sleeping
    }
    private var mayRecover: Bool {
        // Without permission to power on, wait for the existing path monitor
        // to report power returning. Never run a hidden search behind .wifiOff.
        canOfferSearch && (autoJoinEnabled || (manualSearchID != nil && setupIssue == nil))
            && (powerOnWhenDisconnected || (radioPowered != false && setupIssue == nil))
    }
    private func resetBackoff() {
        nextAttempt = cancelledSearchDeadline ?? -TimeInterval.infinity
        protectedRetryStatus = nil
        retries = RetryHistory()
        incompletePowerChecks = 0
    }
    private func invalidate() {
        manualSearchID = nil
        authorization?.invalidate()
        operation?.cancel()
    }
    private func updateIdleStatus() {
        if !autoJoinEnabled { status = .disabled }
        else if preferencesUnreadable { status = .unavailable }
        else if hasExistingConnection { status = .connected }
        else if let setupIssue {
            switch setupIssue {
            case .unreadable: status = .unavailable
            case .permissionRequired: status = .permissionRequired
            case .noKnownNetworks: status = .noKnownNetworks
            case .noSelection: status = .noSelection
            }
        }
        else if preferencesReadOnly || sleeping || !allowRecovery { status = .paused }
        else if radioPowered == false && !powerOnWhenDisconnected { status = .wifiOff }
        else if let protectedRetryStatus { status = protectedRetryStatus }
        else { status = .waiting }
    }

    var searchCancelled: Bool { status == .waiting && cancelledSearchDeadline != nil }

    /// Revoke this scan only. A synchronous OS operation can still be draining,
    /// so keep its task slot until it returns and discard its result.
    func cancelCurrentSearch() {
        guard mayRecover, status == .searching, manualSearchID != nil || (operationRunning && authorization?.isValid == true) else { return }
        invalidate()
        if !autoJoinEnabled {
            noteResult("cancelled")
            updateIdleStatus()
            return
        }
        nextAttempt = monotonicNow() + 30
        cancelledSearchDeadline = nextAttempt
        noteResult("cancelled")
        status = .waiting
    }

    var canRetrySelectedNetworks: Bool {
        ((!autoJoinEnabled && canOfferSearch && operation == nil) || (autoJoinEnabled && mayRecover))
            && setupIssue == nil && startAutomatically && protectedRetryStatus == nil
            && (!operationRunning || searchCancelled) && (status == .waiting || status == .failed)
    }

    /// A manual retry may shorten the quiet period but never overlap an OS call.
    func retrySelectedNetworks() {
        guard canRetrySelectedNetworks else { return }
        if !autoJoinEnabled { searchOnce(); return }
        if cancelledSearchDeadline != nil { cancelledSearchDeadline = nil }
        nextAttempt = monotonicNow()
        invalidate()
        scheduleIfNeeded()
    }
    /// Borrows the same serialized radio slot as recovery. Never writes preferences
    /// or schedules a second attempt on a manual request.
    func searchOnce() {
        guard canOfferSearch, !autoJoinEnabled, setupIssue == nil, manualSearchID == nil,
              operation == nil || operation?.isCancelled == true else { return }
        guard radioPowered != false || powerOnWhenDisconnected else { status = .wifiOff; return }
        guard protectedRetryStatus == nil || nextAttempt <= monotonicNow() else { return }
        // A revoked OS call still owns the radio. Keep just one explicit request
        // until it returns. Cancellation or a context change clears this ID too.
        manualSearchID = UUID()
        nextAttempt = monotonicNow()
        status = .searching
        scheduleIfNeeded()
    }

    private func startManualSearch(_ id: UUID) {
        operationID = id
        operation = Task { [weak self] in
            guard let self else { return }
            defer { self.finishScheduled(id) }
            await self.performAttempt()
            // Power-on returns before any scan. Keep this request cancellable
            // through radio warm-up, then allow one scan but no second power-on.
            guard self.manualSearchID == id, self.status == .poweredOn else { return }
            self.status = .searching
            do { try await self.retrySleep(max(0, self.nextAttempt - self.monotonicNow())) }
            catch { return }
            guard self.manualSearchID == id, self.mayRecover, !Task.isCancelled else { return }
            await self.performAttempt(afterPowerOn: true)
        }
    }

    private func scheduleIfNeeded() {
        guard !isMaintaining, operation == nil else { return }
        if let id = manualSearchID { startManualSearch(id); return }
        guard startAutomatically, mayRecover else { return }
        let id = UUID(); operationID = id
        let wait = max(0, nextAttempt - monotonicNow())
        operation = Task { [weak self, retrySleep] in
            do { if wait > 0 { try await retrySleep(wait) }; try Task.checkCancellation() }
            catch { self?.finishScheduled(id); return }
            await self?.performAttempt()
            self?.finishScheduled(id)
        }
    }
    private func finishScheduled(_ id: UUID) {
        guard !isMaintaining else { return }
        guard operationID == id else { return }
        if manualSearchID == id {
            manualSearchID = nil
            switch status {
            case .waiting, .poweredOn: status = .failed
            case .searching: updateIdleStatus()
            default: break
            }
        }
        operation = nil; operationID = nil
        scheduleIfNeeded()
    }

    /// Offline tests call this with an injected service and startAutomatically: false.
    func refreshOnce() async {
        guard !isMaintaining else { return }
        guard operation == nil else { return }
        let id = UUID(); operationID = id
        // A task handle ensures concurrent refresh calls and context updates cannot overlap scans.
        operation = Task { [weak self] in await self?.performAttempt() }
        await operation?.value
        finishScheduled(id)
    }

    // An unplugged machine can stay in backoff past the lifetime of a memory,
    // with no further path event. Prune the view, never the stored preferences.
    private func removeExpiredTargets() {
        let date = now()
        guard allowedNetworks.contains(where: { !$0.isCurrent(at: date) }) else { return }
        allowedNetworks.removeAll { !$0.isCurrent(at: date) }
        publishPreferences()
        updateIdleStatus()
    }

    private func performAttempt(afterPowerOn: Bool = false) async {
        guard mayRecover, nextAttempt <= monotonicNow(), !Task.isCancelled else { return }
        removeExpiredTargets()
        guard mayRecover else { return }
        operationRunning = true
        defer { operationRunning = false }
        attemptCount = min(attemptCount + 1, 1_000_000_000)
        let token = WiFiRecoveryAuthorization(); authorization = token
        if cancelledSearchDeadline != nil { cancelledSearchDeadline = nil }
        protectedRetryStatus = nil
        nextAttempt = monotonicNow() + retryDelays[retries.target]
        // Incomplete setup may still permit a radio-power check, but no Wi-Fi scan.
        let canSearch = setupIssue == nil
        let selected = canSearch ? allowedNetworks.filter { selectedNetworkIDs.contains($0.id) } : []
        // A prior power-off observation may outlive a successful setPower call.
        // Every request that can scan must remain cancellable until it returns.
        if !selected.isEmpty { status = .searching }
        let attempt = await service.recoverAttempt(.init(networks: selected, allowPowerOn: powerOnWhenDisconnected && !afterPowerOn), authorization: token)
        guard authorization === token, token.isValid, mayRecover, !Task.isCancelled else { return }
        removeExpiredTargets()
        guard mayRecover else { return }
        let result = attempt.result
        lastScanCount = max(0, min(8, attempt.scans))
        lastAssociationCount = max(0, min(8, attempt.associations))
        lastCachedTargetCount = max(0, min(8, attempt.cachedTargets))
        recentNativeFailures = Array((recentNativeFailures + attempt.failures.prefix(8)).suffix(8))
        if result == .joined { joinedCount = min(joinedCount + 1, 1_000_000_000) }
        noteResult(String(describing: result))
        switch result {
        case .cancelled: updateIdleStatus()
        case .alreadyConnected: status = .connected
        case .notFound: status = .waiting
        case .wifiOff: status = .wifiOff
        case .poweredOn: status = .poweredOn
        case .joined: status = .joined
        case .systemConnectionRequired: status = .systemConnectionRequired
        case .permissionRequired: status = .permissionRequired
        case .noSelection: status = allowedNetworks.isEmpty ? .noKnownNetworks : .noSelection
        case .unavailable: status = .unavailable
        case .connectionUnclear: status = .connectionUnclear
        case .radioBusy: status = .waiting
        case .failed: status = .failed
        }
        if powerOnWhenDisconnected && (result == .permissionRequired || result == .noSelection) {
            // Keep two prompt power checks, then back off independently of scan failures.
            // A permission grant, newly selected target or power transition wakes this wait.
            let delay = incompletePowerChecks < 2 ? min(2, retryDelays[0])
                : min(15, retryDelays[incompletePowerChecks - 1])
            incompletePowerChecks = min(incompletePowerChecks + 1, retryDelays.count)
            retries = RetryHistory()
            nextAttempt = monotonicNow() + delay
            return
        }
        incompletePowerChecks = 0
        if result == .poweredOn || result == .joined || result == .alreadyConnected {
            retries = RetryHistory()
            nextAttempt = monotonicNow() + min(2, retryDelays[0])
            return
        }
        let delay: TimeInterval
        switch result {
        case .radioBusy:
            delay = min(15, retryDelays[retries.busy])
            retries.busy = min(retries.busy + 1, retryDelays.count - 1)
        case .notFound, .failed:
            delay = retryDelays[retries.target]
            retries.target = min(retries.target + 1, retryDelays.count - 1)
        default:
            delay = protectedRetryDelays[retries.total]
            protectedRetryStatus = status
        }
        retries.total = min(retries.total + 1, protectedRetryDelays.count - 1)
        nextAttempt = monotonicNow() + delay
    }

    func requestWiFiNamePermission() {
        guard !isMaintaining else { return }
        guard !preferencesReadOnly else { return }
        guard requestsSystemPermission else {
            // Isolated preview grants only a simulated UI state and never constructs CLLocationManager.
            applyPermissionStatus(.authorized)
            return
        }
        // Permission is user-initiated. Never request coordinates or start location updates.
        // Core Location ignores a WhenInUse request from an inactive app. A menu-bar or
        // accessibility action can reach this button without making the app active first.
        if locationManager?.authorizationStatus == .notDetermined && !permissionInteractionPending {
            permissionInteractionPending = true
            NotificationCenter.default.post(name: Notification.Name("SZUConnect.permissionInteraction"),
                object: self, userInfo: ["active": true])
        }
        if NSApplication.shared.isActive {
            locationManager?.requestWhenInUseAuthorization()
        } else {
            if permissionActivationObserver == nil {
                permissionActivationObserver = NotificationCenter.default.addObserver(
                    forName: NSApplication.didBecomeActiveNotification, object: NSApplication.shared, queue: .main) { [weak self] _ in
                        Task { @MainActor [weak self] in self?.requestPermissionAfterActivation() }
                    }
            }
            NSApplication.shared.activate()
        }
    }

    private func requestPermissionAfterActivation() {
        guard !isMaintaining else { return }
        if let permissionActivationObserver { NotificationCenter.default.removeObserver(permissionActivationObserver) }
        permissionActivationObserver = nil
        guard !preferencesReadOnly, requestsSystemPermission, NSApplication.shared.isActive else { return }
        locationManager?.requestWhenInUseAuthorization()
    }

    nonisolated func locationManagerDidChangeAuthorization(_ manager: CLLocationManager) {
        let newStatus = Self.permission(from: manager.authorizationStatus)
        Task { @MainActor [weak self] in
            self?.applyPermissionStatus(newStatus)
        }
    }
    // Shared by the OS delegate and isolated tests; unchanged initial callbacks must not cancel work.
    func applyPermissionStatus(_ newStatus: WiFiNamePermission) {
        guard !isMaintaining else { return }
        if permissionInteractionPending && newStatus != .notRequested {
            permissionInteractionPending = false
            NotificationCenter.default.post(name: Notification.Name("SZUConnect.permissionInteraction"),
                object: self, userInfo: ["active": false])
        }
        guard permissionStatus != newStatus else { return }
        invalidate()
        permissionStatus = newStatus
        if newStatus == .authorized { resetBackoff() }
        onWiFiNamePermissionChanged?()
        updateIdleStatus(); scheduleIfNeeded()
    }
    nonisolated private static func permission(from value: CLAuthorizationStatus) -> WiFiNamePermission {
        switch value {
        case .authorizedAlways: return .authorized
        case .notDetermined: return .notRequested
        default: return .denied
        }
    }
}

enum WiFiPhysicalState: Equatable { case connected, disconnected, unknown }
struct WiFiScanCandidate {
    let id: UUID
    let ssid: String
    let signal: Int
    let isOpen: Bool
}

/// Used only on CoreWLANRecoveryService's private serial queue, including fake radios in tests.
protocol WiFiRecoveryRadio: AnyObject {
    func permissionGranted() -> Bool
    func physicalState() -> WiFiPhysicalState
    func powerState() -> Bool?
    func setPowerOn(validate: () throws -> Void) throws
    // Other selected names can contribute a security veto, never an open candidate.
    func scan(ssid: String, observeOnly: Set<Data>) throws -> [WiFiScanCandidate]
    func cachedNetworks(ssids: [String], observeOnly: Set<Data>) -> [WiFiScanCandidate]
    func associateOpen(_ candidate: WiFiScanCandidate, validate: () throws -> Void) throws
    func discardCandidates()
}

extension WiFiRecoveryRadio {
    func cachedNetworks(ssids: [String], observeOnly: Set<Data>) -> [WiFiScanCandidate] { [] }
    func discardCandidates() {}
}

extension WiFiRecoveryAuthorization {
    /// The interface lookup can outlive cancellation. Check again at the OS call
    /// boundary without holding the cancellation lock across blocking radio I/O.
    func checkBeforeRadioChange() throws {
        guard isValid else { throw CancellationError() }
    }
}

final class CoreWLANRecoveryService: WiFiRecoveryServicing, @unchecked Sendable {
    private struct Target: Hashable {
        let id: String
        let bytes: Data
        init(_ network: WiFiRecoveryNetwork) {
            id = network.id
            bytes = Data(network.ssid.utf8)
        }
    }
    private struct ExpiredTarget: Error {}
    private struct RadioBlocked: Error { let result: WiFiRecoveryResult }

    private let queue = DispatchQueue(label: "local.SZUConnect.wifi-recovery", qos: .utility)
    private let radio: any WiFiRecoveryRadio
    private let now: @Sendable () -> Date
    // Only the serial radio queue touches this set. Evidence ends when a selected
    // record is removed, expires, changes SSID bytes, or the service goes away.
    private var protectedTargets: Set<Target> = []
    init(radio: any WiFiRecoveryRadio = CoreWLANRecoveryRadio(), now: @escaping @Sendable () -> Date = { Date() }) {
        self.radio = radio
        self.now = now
    }

    func retainProtection(for selected: [WiFiRecoveryNetwork]) {
        let remaining = Set(selected.map(Target.init))
        queue.async { [self] in protectedTargets.formIntersection(remaining) }
    }

    func recover(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryResult {
        await recoverAttempt(request, authorization: authorization).result
    }
    func recoverAttempt(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization) async -> WiFiRecoveryAttempt {
        await withCheckedContinuation { continuation in
            queue.async { [self] in
                var details = WiFiRecoveryAttempt(result: .cancelled)
                let result = recoverSerial(request, authorization: authorization, details: &details)
                continuation.resume(returning: WiFiRecoveryAttempt(result: result, scans: details.scans,
                    associations: details.associations, cachedTargets: details.cachedTargets, failures: details.failures))
            }
        }
    }
    private static func isBusy(_ error: Error) -> Bool {
        // CoreWLAN may wrap POSIX errors. Only inspect the bounded underlying-error chain.
        var native = error as NSError
        for _ in 0..<4 {
            if native.domain == NSPOSIXErrorDomain { return native.code == Int(EBUSY) }
            guard let underlying = native.userInfo[NSUnderlyingErrorKey] as? Error else { break }
            native = underlying as NSError
        }
        return false
    }
    private func recoverSerial(_ request: WiFiRecoveryRequest, authorization: WiFiRecoveryAuthorization,
                               details: inout WiFiRecoveryAttempt) -> WiFiRecoveryResult {
        guard authorization.isValid, request.networks.count <= 8,
              request.networks.allSatisfy(\.isValid) else { return .cancelled }
        defer { radio.discardCandidates() }
        func gate() -> WiFiRecoveryResult? {
            guard authorization.isValid else { return .cancelled }
            let state = radio.physicalState()
            guard authorization.isValid else { return .cancelled }
            switch state {
            case .connected: return .alreadyConnected
            case .unknown: return .connectionUnclear
            case .disconnected: return nil
            }
        }
        if let result = gate() { return result }
        guard let powered = radio.powerState() else { return .unavailable }
        if !powered {
            guard request.allowPowerOn else { return .wifiOff }
            do {
                // CoreWLAN has no cancellable association/power API. Recheck immediately before entry;
                // invalidation while an OS call is executing rejects its result and all later actions.
                guard authorization.isValid else { return .cancelled }
                try radio.setPowerOn {
                    if let result = gate() { throw RadioBlocked(result: result) }
                }
                return authorization.isValid ? .poweredOn : .cancelled
            } catch let blocked as RadioBlocked {
                return blocked.result
            } catch {
                if authorization.isValid { details.failures.append(.init(stage: .power, error: error)) }
                return authorization.isValid ? .failed : .cancelled
            }
        }
        guard radio.permissionGranted() else { return .permissionRequired }
        let date = now()
        let targets = request.networks.filter { $0.isCurrent(at: date) }
        let selected = Set(targets.map(Target.init))
        if !request.networks.isEmpty { protectedTargets.formIntersection(selected) }
        guard !targets.isEmpty else { return .noSelection }
        func stillSelected(_ ssid: String) -> Bool {
            let date = now()
            return targets.contains { $0.isCurrent(at: date) && $0.ssid.utf8.elementsEqual(ssid.utf8) }
        }
        func searchGate() -> WiFiRecoveryResult? {
            guard authorization.isValid else { return .cancelled }
            guard let powered = radio.powerState() else { return .unavailable }
            guard powered else { return .wifiOff }
            guard radio.permissionGranted() else { return .permissionRequired }
            return gate()
        }
        var protectedNames = Set(protectedTargets.map(\.bytes))
        func observationOnly(excluding candidates: Set<Data>) -> Set<Data> {
            let date = now()
            return Set(targets.compactMap { target in
                guard target.isCurrent(at: date) else { return nil }
                let bytes = Data(target.ssid.utf8)
                return candidates.contains(bytes) || protectedNames.contains(bytes) ? nil : bytes
            })
        }
        // Process the whole snapshot before choosing a candidate. Even a weaker
        // protected row rules out every OPEN namesake, including later rounds.
        // A cancelled read can still reveal a protected target. Only that veto
        // survives the call. Discard all open candidates when authorization ends.
        func openCandidates(_ rows: [WiFiScanCandidate], among names: Set<Data>) -> [Data: WiFiScanCandidate] {
            var strongest: [Data: WiFiScanCandidate] = [:]
            let observedAt = now()
            for row in rows {
                let bytes = Data(row.ssid.utf8)
                guard !protectedNames.contains(bytes) else { continue }
                if !row.isOpen {
                    // A blocking read may outlive just one of several same-name records.
                    let current = targets.filter {
                        $0.isCurrent(at: observedAt) && $0.ssid.utf8.elementsEqual(bytes)
                    }
                    guard !current.isEmpty else { continue }
                    protectedNames.insert(bytes)
                    strongest.removeValue(forKey: bytes)
                    protectedTargets.formUnion(current.map(Target.init))
                } else if names.contains(bytes), strongest[bytes].map({ $0.signal < row.signal }) ?? true {
                    strongest[bytes] = row
                }
            }
            return strongest
        }
        var sawFailure = false
        let allowedBytes = Set(selected.map(\.bytes))
        let allowed = allowedBytes.sorted { $0.lexicographicallyPrecedes($1) }.map { String(decoding: $0, as: UTF8.self) }
        var pending = allowed.filter { !protectedNames.contains(Data($0.utf8)) }[...]
        var emptyScans: [String] = []
        var busyCache: [Data: WiFiScanCandidate]?
        while let ssid = pending.popFirst() {
            let bytes = Data(ssid.utf8)
            guard !protectedNames.contains(bytes) else { continue }
            var stage = WiFiRecoveryFailure.Stage.scan
            do {
                let candidate: WiFiScanCandidate?
                if let busyCache {
                    candidate = busyCache[bytes]
                } else {
                    if let result = searchGate() { return result }
                    guard stillSelected(ssid) else { continue }
                    // Directed scans only. Other results never broaden the selected targets.
                    details.scans += 1
                    let rows = try radio.scan(ssid: ssid, observeOnly: observationOnly(excluding: [bytes]))
                    candidate = openCandidates(rows, among: [bytes])[bytes]
                    guard authorization.isValid else { return .cancelled }
                    if candidate == nil && !protectedNames.contains(bytes) { emptyScans.append(ssid) }
                }
                guard authorization.isValid else { return .cancelled }
                guard let chosen = candidate else { continue }
                // Scans and native cache reads can both outlive a memory.
                guard stillSelected(ssid) else { continue }
                guard authorization.isValid else { return .cancelled }
                stage = .association
                try radio.associateOpen(chosen) {
                    // Resolve the interface first. Reuse the final physical check here so
                    // a cable or hotspot arriving during lookup prevents the OS call.
                    if let result = searchGate() { throw RadioBlocked(result: result) }
                    guard stillSelected(ssid) else { throw ExpiredTarget() }
                    try authorization.checkBeforeRadioChange()
                    details.associations += 1
                }
                return authorization.isValid ? .joined : .cancelled
            } catch let blocked as RadioBlocked {
                return blocked.result
            } catch is ExpiredTarget {
                guard authorization.isValid else { return .cancelled }
                continue
            } catch {
                // One failed target must not starve the other remembered networks. Recheck
                // cancellation and physical state before permitting another directed attempt.
                if let result = searchGate() { return result }
                details.failures.append(.init(stage: stage, error: error))
                guard Self.isBusy(error) else { sawFailure = true; continue }
                guard stage == .scan else { return .radioBusy }
                // One OS snapshot replaces all further scans. Include earlier empty scans,
                // never a known encrypted target, failed scan or attempted association.
                let eligible = (emptyScans + [ssid] + pending).filter {
                    !protectedNames.contains(Data($0.utf8)) && stillSelected($0)
                }
                guard !eligible.isEmpty else { break }
                let eligibleBytes = Set(eligible.map { Data($0.utf8) })
                let rows = radio.cachedNetworks(ssids: eligible, observeOnly: observationOnly(excluding: eligibleBytes))
                let cached = openCandidates(rows, among: eligibleBytes)
                guard authorization.isValid else { return .cancelled }
                busyCache = cached
                details.cachedTargets = cached.count
                pending = eligible[...]
            }
        }
        let finishedAt = now()
        let remaining = targets.filter { $0.isCurrent(at: finishedAt) }
        guard !remaining.isEmpty else { return .noSelection }
        if sawFailure { return .failed }
        if busyCache != nil { return .radioBusy }
        // A protected name must not delay retries for another target that is out of range.
        return remaining.allSatisfy { protectedNames.contains(Data($0.ssid.utf8)) }
            ? .systemConnectionRequired : .notFound
    }
}

/// No system preferences enumeration and no keychain reads. Only open Wi-Fi can be associated.
final class CoreWLANRecoveryRadio: WiFiRecoveryRadio {
    private var cache: [UUID: (interfaceName: String, network: CWNetwork)] = [:]
    func discardCandidates() { cache.removeAll() }
    func permissionGranted() -> Bool { WiFiNameAccess.granted() }
    func powerState() -> Bool? { CWWiFiClient.shared().interface()?.powerOn() }
    func setPowerOn(validate: () throws -> Void) throws {
        guard let interface = CWWiFiClient.shared().interface() else { throw CocoaError(.featureUnsupported) }
        try validate()
        try interface.setPower(true)
    }
    func scan(ssid: String, observeOnly: Set<Data>) throws -> [WiFiScanCandidate] {
        cache.removeAll()
        guard let interface = CWWiFiClient.shared().interface(),
              let name = interface.interfaceName, !name.isEmpty else { throw CocoaError(.featureUnsupported) }
        let target = Data(ssid.utf8)
        let results = try interface.scanForNetworks(withSSID: target)
        return candidates(in: results, matching: [target], observeOnly: observeOnly, interface: name, cached: false)
    }
    func cachedNetworks(ssids: [String], observeOnly: Set<Data>) -> [WiFiScanCandidate] {
        cache.removeAll()
        guard let interface = CWWiFiClient.shared().interface(),
              let name = interface.interfaceName, !name.isEmpty,
              let results = interface.cachedScanResults() else { return [] }
        return candidates(in: results, matching: Set(ssids.map { Data($0.utf8) }),
                          observeOnly: observeOnly, interface: name, cached: true)
    }
    // Keep at most one native handle per requested name and only until the attempt ends.
    // Neither a directed scan nor the OS cache establishes campus identity or trust.
    private func candidates(in results: Set<CWNetwork>, matching requested: Set<Data>,
                            observeOnly: Set<Data>, interface: String, cached: Bool) -> [WiFiScanCandidate] {
        var protected: Set<Data> = []
        var strongest: [Data: CWNetwork] = [:]
        for network in results {
            guard let bytes = network.ssidData, requested.contains(bytes) || observeOnly.contains(bytes),
                  !protected.contains(bytes) else { continue }
            // Even a redacted protected row vetoes an OPEN namesake. Never keep
            // a native handle for an unrequested name or an unsafe cache entry.
            guard network.supportsSecurity(.none) else {
                protected.insert(bytes)
                strongest.removeValue(forKey: bytes)
                continue
            }
            guard requested.contains(bytes), !cached || !(network.bssid ?? "").isEmpty else { continue }
            if strongest[bytes].map({ $0.rssiValue < network.rssiValue }) ?? true { strongest[bytes] = network }
        }
        var rows = protected.map {
            WiFiScanCandidate(id: UUID(), ssid: String(decoding: $0, as: UTF8.self), signal: 0, isOpen: false)
        }
        for (bytes, network) in strongest {
            let id = UUID(); cache[id] = (interface, network)
            rows.append(WiFiScanCandidate(id: id, ssid: String(decoding: bytes, as: UTF8.self),
                                          signal: network.rssiValue, isOpen: true))
        }
        return rows
    }
    func associateOpen(_ candidate: WiFiScanCandidate, validate: () throws -> Void) throws {
        // The default interface may have changed since the scan. Never move a candidate to another radio.
        guard candidate.isOpen, let entry = cache.removeValue(forKey: candidate.id),
              entry.network.ssidData == Data(candidate.ssid.utf8), entry.network.supportsSecurity(.none),
              let interface = CWWiFiClient.shared().interface(), interface.interfaceName == entry.interfaceName,
              interface.powerOn() else {
            throw CocoaError(.featureUnsupported)
        }
        // CWInterface.h requires passphrases for personal security. Never assume nil reuses saved secrets.
        try validate()
        try interface.associate(to: entry.network, password: nil)
    }

    /// Empty/redacted SSID is never used as evidence of being disconnected.
    static func classifyLink(powered: Bool, visibleAssociation: Bool, linkActive: Bool?,
                             hasAddress: Bool, interfaceRunning: Bool?, serviceActive: Bool) -> WiFiPhysicalState {
        if visibleAssociation || linkActive == true { return .connected }
        if !powered || linkActive == false || interfaceRunning == false { return .disconnected }
        if hasAddress { return .connected }
        // serviceActive is a service state, not proof of association or disconnection.
        _ = serviceActive
        return .unknown
    }

    /// Link-local and loopback addresses survive some link transitions; they cannot prove an active network.
    static func usableAddress(_ text: String) -> Bool {
        var v4 = in_addr()
        if inet_pton(AF_INET, text, &v4) == 1 {
            let octets = withUnsafeBytes(of: v4.s_addr) { Array($0) }
            return octets[0] != 0 && octets[0] != 127 && octets[0] < 224
                && !(octets[0] == 169 && octets[1] == 254)
        }
        var v6 = in6_addr()
        guard inet_pton(AF_INET6, text, &v6) == 1 else { return false }
        let bytes = withUnsafeBytes(of: v6) { Array($0) }
        guard bytes.count == 16 else { return false }
        return !bytes.allSatisfy({ $0 == 0 }) && !(bytes.prefix(15).allSatisfy({ $0 == 0 }) && bytes[15] == 1)
            && !(bytes[0] == 0xfe && bytes[1] & 0xc0 == 0x80) && bytes[0] != 0xff
    }

    private static func addressText(_ address: UnsafePointer<sockaddr>) -> String? {
        let family = Int32(address.pointee.sa_family)
        var buffer = [CChar](repeating: 0, count: Int(INET6_ADDRSTRLEN))
        let converted: Bool
        if family == AF_INET {
            var bytes = UnsafeRawPointer(address).assumingMemoryBound(to: sockaddr_in.self).pointee.sin_addr
            converted = inet_ntop(AF_INET, &bytes, &buffer, socklen_t(buffer.count)) != nil
        } else if family == AF_INET6 {
            var bytes = UnsafeRawPointer(address).assumingMemoryBound(to: sockaddr_in6.self).pointee.sin6_addr
            converted = inet_ntop(AF_INET6, &bytes, &buffer, socklen_t(buffer.count)) != nil
        } else { return nil }
        return converted ? String(cString: buffer) : nil
    }

    func physicalState() -> WiFiPhysicalState {
        guard let store = SCDynamicStoreCreate(nil, "local.SZUConnect.wifi-gate" as CFString, nil, nil),
              let interfaces = SCNetworkInterfaceCopyAll() as? [SCNetworkInterface],
              let links = SCDynamicStoreCopyMultiple(store, nil, [NetworkLinkRecords.pattern] as CFArray)
                as? [String: Any] else { return .unknown }
        let wifi = CWWiFiClient.shared().interfaces() ?? []
        var flagsByName: [String: UInt32] = [:]
        var addresses: Set<String> = []
        var head: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&head) == 0 else { return .unknown }
        defer { if let head { freeifaddrs(head) } }
        var current = head
        while let pointer = current {
            let item = pointer.pointee; current = item.ifa_next
            let name = String(cString: item.ifa_name)
            flagsByName[name] = item.ifa_flags
            if let address = item.ifa_addr, let text = Self.addressText(address), Self.usableAddress(text),
               item.ifa_flags & UInt32(IFF_UP) != 0 { addresses.insert(name) }
        }
        var observed = 0
        var uncertain = false
        for interface in interfaces {
            guard let rawType = SCNetworkInterfaceGetInterfaceType(interface),
                  rawType == kSCNetworkInterfaceTypeEthernet || rawType == kSCNetworkInterfaceTypeIEEE80211,
                  let rawName = SCNetworkInterfaceGetBSDName(interface) else { continue }
            let name = rawName as String
            let wireless = wifi.first { $0.interfaceName == name }
            let link = NetworkLinkRecords.link(name, in: links)
            let flags = flagsByName[name]
            // Configured but absent wired adapters are not live interfaces and cannot block recovery.
            if flags == nil && link == nil && wireless == nil { continue }
            let state = Self.classifyLink(powered: wireless?.powerOn() ?? true,
                visibleAssociation: !(wireless?.ssid() ?? "").isEmpty || !(wireless?.bssid() ?? "").isEmpty,
                linkActive: link?["Active"] as? Bool, hasAddress: addresses.contains(name),
                interfaceRunning: flags.map { $0 & UInt32(IFF_RUNNING) != 0 }, serviceActive: wireless?.serviceActive() ?? false)
            observed += 1
            if state == .connected { return .connected }
            uncertain = uncertain || state == .unknown
        }
        return observed == 0 || uncertain ? .unknown : .disconnected
    }
}
#endif
