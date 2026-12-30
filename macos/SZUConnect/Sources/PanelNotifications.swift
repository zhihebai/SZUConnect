#if os(macOS)
import UserNotifications
import AppKit

/// Local only. A background round can cause at most one notice for the same
/// unresolved issue. Network names, credentials and server text never leave the view.
@MainActor
struct PanelNoticeGate {
    enum Decision: Equatable { case none, clear, send(String) }
    private var previous: String?
    private var nextNotice: TimeInterval = 0
    private var revision: UInt?
    private var automaticRound = false

    mutating func evaluate(_ reading: LinkPresentation, visible: Bool, enabled: Bool, automatic: Bool,
                           revision: UInt, busy: Bool, uptime: TimeInterval) -> Decision {
        let changed = self.revision != revision
        self.revision = revision
        let clear = changed || visible || !enabled
        let withdraw = clear && previous != nil
        if clear {
            previous = nil
            automaticRound = false
        }
        guard !visible, enabled else { return withdraw ? .clear : .none }
        if automatic { automaticRound = true }
        guard !automatic, !busy, !reading.isActive else { return withdraw ? .clear : .none }
        defer { automaticRound = false }
        guard let text = Self.message(reading) else {
            let remove = withdraw || previous != nil
            previous = nil
            return remove ? .clear : .none
        }
        guard automaticRound, previous != text, uptime >= nextNotice else { return withdraw ? .clear : .none }
        previous = text
        nextNotice = uptime + 300
        return .send(text)
    }

    static func message(_ reading: LinkPresentation) -> String? {
        if reading.actions.contains(.update) { return SharedCopy.t("workspace.panel.rejectedMessage") }
        if reading.offers(.teaching) { return SharedCopy.t("workspace.panel.areaMessage") }
        if reading.actions.contains(.direct) { return SharedCopy.t("workspace.panel.directMessage") }
        if reading.actions.contains(.full) {
            return reading.tone == .danger ? SharedCopy.t("workspace.panel.securityMessage") : SharedCopy.t("workspace.panel.uncertainMessage")
        }
        if reading.actions.contains(.retryLogin) { return SharedCopy.t("workspace.panel.failedMessage") }
        return nil
    }
}

@MainActor
final class PanelNotifications: NSObject, UNUserNotificationCenterDelegate {
    private weak var session: PanelSession?
    private static let identifier = "SZUConnect.action"
    private static let updateID = "SZUConnect.release"
    private var noticeGeneration = 0
    private var pendingUpdate: String?
    private var gate = PanelNoticeGate()
    private var pending = false

    init(_ session: PanelSession) { self.session = session }

    func attach() {
        guard session?.allowsNotifications == true else { return }
        UNUserNotificationCenter.current().delegate = self
    }

    // Update alerts never request permission on launch. The in-panel action
    // remains available even when Notification Center is disabled.
    func updateAvailable(_ version: String?) {
        guard let session, session.allowsNotifications, !session.model.isPreview else { return }
        if let version, version == pendingUpdate { return }
        noticeGeneration &+= 1
        let generation = noticeGeneration
        pendingUpdate = nil
        let center = UNUserNotificationCenter.current()
        let ids = [Self.updateID]
        center.removePendingNotificationRequests(withIdentifiers: ids)
        center.removeDeliveredNotifications(withIdentifiers: ids)
        guard let version, session.updates.shouldNotify(version) else { return }
        pendingUpdate = version
        Task { [weak self, weak session] in
            defer {
                if self?.noticeGeneration == generation { self?.pendingUpdate = nil }
            }
            let settings = await center.notificationSettings()
            guard let self, let session, generation == noticeGeneration, session.updates.shouldNotify(version),
                  settings.authorizationStatus == .authorized || settings.authorizationStatus == .provisional else { return }
            let content = UNMutableNotificationContent()
            content.title = SharedCopy.f("workspace.updates.found", ["version": version])
            content.body = SharedCopy.t("workspace.updates.notice")
            do {
                try await center.add(UNNotificationRequest(identifier: Self.updateID, content: content, trigger: nil))
                if generation == noticeGeneration { session.updates.markNotified(version) }
                else if session.updates.announcement == nil { center.removeDeliveredNotifications(withIdentifiers: ids) }
            } catch { /* Keep the in-app reminder. */ }
        }
    }

    func setEnabled(_ value: Bool) {
        guard let session, let defaults = session.model.userInterfaceDefaults, !pending else { return }
        if !value {
            defaults.set(false, forKey: "actionNotifications")
            session.alertsEnabled = false
            clear()
            return
        }
        pending = true
        Task { [weak self, weak session] in
            defer { self?.pending = false }
            let granted = (try? await UNUserNotificationCenter.current().requestAuthorization(options: [.alert])) == true
            guard let session, let defaults = session.model.userInterfaceDefaults else { return }
            defaults.set(granted, forKey: "actionNotifications")
            session.alertsEnabled = granted
            if !granted { session.say(SharedCopy.t("workspace.panel.deniedNotifications")) }
        }
    }
    func clear() {
        gate = PanelNoticeGate()
        withdraw()
    }

    private func withdraw() {
        guard session?.allowsNotifications == true else { return }
        let center = UNUserNotificationCenter.current()
        center.removePendingNotificationRequests(withIdentifiers: [Self.identifier])
        center.removeDeliveredNotifications(withIdentifiers: [Self.identifier])
    }

    func observe(_ reading: LinkPresentation, visible: Bool) {
        guard let session, session.alertsEnabled && session.allowsNotifications else { return }
        let model = session.model
        let decision = gate.evaluate(reading, visible: visible, enabled: session.enabled,
                                     automatic: model.runningAutomaticOperation, revision: model.networkRevision,
                                     busy: model.busy, uptime: ProcessInfo.processInfo.systemUptime)
        if decision == .clear { withdraw() }
        guard case let .send(text) = decision else { return }
        let content = UNMutableNotificationContent()
        content.title = SharedCopy.t("app.name")
        content.body = text
        let notice = UNNotificationRequest(identifier: Self.identifier, content: content, trigger: nil)
        UNUserNotificationCenter.current().add(notice, withCompletionHandler: nil)
    }

    nonisolated func userNotificationCenter(_ center: UNUserNotificationCenter, didReceive response: UNNotificationResponse,
                                             withCompletionHandler completionHandler: @escaping () -> Void) {
        Task { @MainActor [weak self] in
            if response.actionIdentifier == UNNotificationDefaultActionIdentifier {
                if response.notification.request.identifier == Self.updateID {
                    self?.session?.owner?.perform(.updates)
                } else {
                    self?.session?.owner?.present()
                }
            }
            completionHandler()
        }
    }
}
#endif
