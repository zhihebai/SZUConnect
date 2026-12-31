#if os(macOS)
import AppKit
import Observation

@MainActor @Observable final class ApplicationUpdates {
    enum Phase: Equatable {
        case idle, checking, latest, available, downloading(Int), verifying, ready, installing
        case failed, unavailable, rejected, needsMove, retryInstall
        var working: Bool {
            switch self {
            case .checking, .downloading, .verifying, .installing: true
            default: false
            }
        }
    }

    private(set) var phase = Phase.idle
    private(set) var relaunchScheduled = false
    var onReleaseChange: (() -> Void)?
    var onNoticeChange: ((String?) -> Void)?
    private(set) var release: MacRelease?
    private var dismissedVersions: Set<String>
    private var notifiedVersions: Set<String>
    private static let dismissedKey = "dismissedUpdateVersion"
    private static let notifiedKey = "notifiedUpdateVersion"

    // Keep the single-version keys readable by earlier builds after a rollback.
    private static func history(_ key: String, in defaults: UserDefaults?) -> Set<String> {
        var values = defaults?.stringArray(forKey: key + "s") ?? []
        if let last = defaults?.string(forKey: key) { values.append(last) }
        return Set(values.filter { MacVersion($0) != nil })
    }

    private func save(_ versions: Set<String>, latest: String, key: String) {
        defaults?.set(versions.sorted(), forKey: key + "s")
        defaults?.set(latest, forKey: key)
    }

    var announcement: String? {
        guard automatic, permitted, let value = release?.version.text, !dismissedVersions.contains(value) else { return nil }
        return value
    }

    func dismissAnnouncement() {
        guard let announcement else { return }
        dismissedVersions.insert(announcement)
        save(dismissedVersions, latest: announcement, key: Self.dismissedKey)
        onNoticeChange?(nil)
    }

    private var pendingNotification: String? {
        guard let announcement, !notifiedVersions.contains(announcement) else { return nil }
        return announcement
    }

    func shouldNotify(_ value: String) -> Bool {
        value == pendingNotification
    }

    func markNotified(_ value: String) {
        guard shouldNotify(value) else { return }
        notifiedVersions.insert(value)
        save(notifiedVersions, latest: value, key: Self.notifiedKey)
    }
    private(set) var automatic: Bool
    private let defaults: UserDefaults?
    private let version: MacVersion?
    private let enabled: () -> Bool
    private let online: () -> Bool
    private let client: MacReleaseClient
    private var staged: StagedMacUpdate?
    private var operation: Task<Void, Never>?
    private var timer: Task<Void, Never>?
    private var background = false
    private var revision: UInt64 = 0
    private var lastCheck: ContinuousClock.Instant?
    private var retryDelay: Duration?
    static func nextRetry(after previous: Duration?) -> Duration {
        min(Self.interval, (previous ?? .seconds(30)) * 2)
    }
    private static let interval: Duration = .seconds(900)
    private var timeUntilCheck: Duration {
        guard let lastCheck else { return .zero }
        return max(.zero, (retryDelay ?? Self.interval) - lastCheck.duration(to: .now))
    }
    private var shouldCheck: Bool {
        guard automatic, permitted, online(), !phase.working, !background, staged == nil else { return false }
        return timeUntilCheck == .zero
    }
    private static let preference = "automaticReleaseChecks"
    var permitted: Bool { defaults != nil && version != nil && enabled() }

    init(defaults: UserDefaults?, version: String = AppBuildInfo.version,
         enabled: @escaping () -> Bool, online: @escaping () -> Bool,
         feed: (@Sendable () async throws -> Data)? = nil) {
        self.defaults = defaults
        self.version = MacVersion(version)
        self.enabled = enabled
        self.online = online
        client = feed.map { MacReleaseClient(readFeed: $0, fallback: { _ in throw UpdateFailure.unavailable }) } ?? .shared
        dismissedVersions = Self.history(Self.dismissedKey, in: defaults)
        notifiedVersions = Self.history(Self.notifiedKey, in: defaults)
        automatic = defaults != nil && (defaults?.object(forKey: Self.preference) as? Bool ?? true)
    }

    func start() {
        guard permitted, automatic, timer == nil else { return }
        schedule(after: .seconds(10))
    }

    private func schedule(after delay: Duration) {
        timer?.cancel()
        timer = Task { [weak self] in
            do {
                try await Task.sleep(for: delay)
                while !Task.isCancelled, self != nil {
                    self?.checkIfDue()
                    let remaining = self?.timeUntilCheck ?? .zero
                    try await Task.sleep(for: remaining > .zero ? remaining : Self.interval,
                                         tolerance: .seconds(15), clock: .continuous)
                }
            } catch {}
        }
    }

    func checkIfDue() {
        if shouldCheck { check(quietly: true) }
    }

    func setAutomatic(_ value: Bool) {
        guard permitted, value != automatic else { return }
        automatic = value
        defaults?.set(value, forKey: Self.preference)
        timer?.cancel()
        timer = nil
        if value { start() }
        else {
            if background { cancel() }
            onNoticeChange?(nil)
        }
    }

    func check(quietly: Bool = false) {
        guard permitted, let version, !phase.working, staged == nil else { return }
        if quietly {
            guard automatic, online(), !background else { return }
        } else if background {
            operation?.cancel()
        }
        lastCheck = .now
        background = quietly
        revision &+= 1
        let token = revision
        if !quietly { phase = .checking }
        operation = Task { [weak self, client] in
            do {
                var latest = try await client.newest(after: version)
                guard let self, revision == token else { return }
                background = false
                guard permitted else { cancel(); return }
                retryDelay = nil
                // The checksum fallback has no release text.
                if let item = latest, let previous = release, item.sameInstaller(as: previous) {
                    if item.changes.isEmpty { latest = previous }
                    else if item.changes != previous.changes { release = item }
                }
                if quietly, latest == release, phase != .failed, phase != .unavailable {
                    if latest == nil { onNoticeChange?(nil) }
                    // Retry an unacknowledged notice only on a normal successful poll.
                    else if let pendingNotification { onNoticeChange?(pendingNotification) }
                    return
                }
                let changed = release != latest
                release = latest
                phase = latest != nil ? .available : quietly ? .idle : .latest
                if changed { onReleaseChange?() }
                if quietly || latest == nil { onNoticeChange?(pendingNotification) }
                else if let announcement { markNotified(announcement) }
            } catch {
                guard let self, revision == token else { return }
                background = false
                if permitted && automatic && timer != nil {
                    retryDelay = Self.nextRetry(after: retryDelay)
                    lastCheck = .now
                    schedule(after: timeUntilCheck)
                }
                if !quietly {
                    phase = (error as? UpdateFailure) == .unavailable ? .unavailable : .failed
                }
            }
        }
    }

    func downloadAndInstall(
        fetch: @escaping @Sendable (MacRelease, @escaping @Sendable (Int) -> Void) async throws -> Data = { try await MacReleaseClient.fetch($0, progress: $1) },
        prepare: @escaping @Sendable (MacRelease, Data) async throws -> StagedMacUpdate = { try UpdateInstaller.prepare($0, data: $1) },
        whenReady: @escaping @MainActor () -> Bool
    ) {
        guard permitted, let release, phase == .available, staged == nil else { return }
        dismissAnnouncement()
        cancel()
        let token = revision
        phase = .downloading(0)
        operation = Task { [weak self] in
            do {
                let bytes = try await fetch(release) { [weak self] percent in
                    Task { @MainActor in
                        guard let self, self.revision == token, case .downloading(let old) = self.phase, percent > old else { return }
                        self.phase = .downloading(percent)
                    }
                }
                guard let self, revision == token else { return }
                guard permitted else { cancel(); return }
                phase = .verifying
                let item = try await prepare(release, bytes)
                guard token == revision, permitted else {
                    Task.detached { item.discard() }
                    if token == revision { cancel() }
                    return
                }
                staged = item
                phase = .ready
                install(whenReady: whenReady)
            } catch {
                guard let self, revision == token else { return }
                switch error as? UpdateFailure {
                case .location: phase = .needsMove
                case .invalid: phase = .rejected
                default: phase = phase == .verifying ? .rejected : .failed
                }
            }
        }
    }

    func install(whenReady: @escaping @MainActor () -> Bool) {
        guard permitted, let staged, let release, phase == .ready, whenReady() else { return }
        let token = revision
        phase = .installing
        operation = Task { [weak self] in
            do {
                try await UpdateInstaller.recheck(staged, version: release.version)
                guard let self, token == revision else {
                    Task.detached { staged.discard() }
                    return
                }
                guard permitted, whenReady() else { phase = .ready; return }
                try staged.exchange {
                    guard self.revision == token, self.permitted, whenReady(), !Task.isCancelled
                    else { throw CancellationError() }
                    try staged.scheduleReopen()
                }
                self.staged = nil
                relaunchScheduled = true
                NSApp.terminate(nil)
            } catch {
                await staged.recover(after: error)
                guard let self, revision == token else { return }
                self.staged = nil
                phase = .retryInstall
            }
        }
    }

    func cancel() {
        revision &+= 1
        operation?.cancel()
        operation = nil
        background = false
        if let staged {
            self.staged = nil
            // Installation owns cleanup until any in-flight swap has rolled back.
            if phase != .installing { staged.discard() }
        }
        phase = release == nil ? .idle : .available
    }

    func stop() {
        timer?.cancel()
        timer = nil
        cancel()
    }
}
#endif
