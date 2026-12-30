#if os(macOS)
import Foundation

enum LinkAction: String, Equatable, Identifiable {
    case check, testAgain, full, login, loginForm, update, retryLogin, cancel, force, resume, repairJournal
    case deny, once, allow, teaching, dormitory, find, retryFind, location, wireless, direct, account
    var id: String { rawValue }
    var label: String {
        switch self {
        case .check, .full: SharedCopy.t("workspace.panel.check")
        case .testAgain: SharedCopy.t("workspace.checkAgain")
        case .login: SharedCopy.t("workspace.panel.signIn")
        case .loginForm: SharedCopy.t("workspace.panel.loginForm")
        case .update: SharedCopy.t("workspace.panel.update")
        case .retryLogin, .retryFind: SharedCopy.t("action.retry")
        case .cancel: SharedCopy.t("action.cancel")
        case .force: SharedCopy.t("workspace.panel.force")
        case .resume: SharedCopy.t("workspace.panel.resume")
        case .repairJournal: SharedCopy.t("workspace.panel.journalRepair")
        case .deny: SharedCopy.t("workspace.panel.deny")
        case .once: SharedCopy.t("workspace.panel.once")
        case .allow: SharedCopy.t("workspace.panel.allow")
        case .teaching: SharedCopy.t("hold.area.teaching")
        case .dormitory: SharedCopy.t("hold.area.dormitory")
        case .find: SharedCopy.t("workspace.panel.find")
        case .wireless, .location: SharedCopy.t("workspace.panel.systemSettings")
        case .direct: SharedCopy.t("workspace.panel.directFix")
        case .account: SharedCopy.t("workspace.routeSetting")
        }
    }
    var prominent: Bool {
        switch self {
        case .check, .testAgain, .full, .login, .loginForm, .update, .retryLogin, .allow,
             .find, .retryFind, .location, .wireless, .direct, .account: true
        default: false
        }
    }
    var isCheck: Bool { self == .check || self == .testAgain || self == .full }
}

/// A menu can outlive the network result that determined its login action.
struct PanelLoginOffer: Equatable {
    let force: Bool
    let inMenu: Bool
    private let network: UInt
    private let result: UInt64
    private let action: UInt64
    var label: String { SharedCopy.t(force ? "workspace.panel.force" : "workspace.panel.loginForm") }

    @MainActor init?(_ model: AppModel) {
        guard let report = model.lastInternetCheck, let stamp = model.lastCheckedAt,
              !ConnectivityPresentation.expired(stamp, now: model.presentationDate) else { return nil }
        if model.canOfferPartialLogin { force = false }
        else if model.canOfferForcedLogin { force = true }
        else { return nil }
        // A website or its proxy can fail independently of the campus session.
        inMenu = report.hasOnlyWebsiteIssues && !report.hasCampusRecoveryEvidence
        network = model.networkRevision
        result = model.connectivityResultRevision
        action = model.manualActionRevision
    }
}

struct LinkPresentation: Equatable {
    enum Position { case connected, network, campus, uncertain, disconnected }
    enum Tone { case normal, warning, danger, inactive }
    enum Symbol: Hashable { case connected, active, cut, disconnected, unknown }
    var title: String
    var subtitle: String
    var actions = [LinkAction]()
    var position: Position = .connected
    var lift: CGFloat = 0
    var tone: Tone = .warning
    var checking = false
    /// 双连接时显示另一条路径的状态。
    var note: String?
    /// 保护性暂停期间保留自动登录偏好。
    var paused = false
    struct Question: Equatable {
        let title: String
        let detail: String
        let actions: [LinkAction]
    }
    var question: Question?
    var time: Date?
    var showsResult = true
    var probing = false
    var attachment: UInt64 = 0
    var isActive: Bool { checking || actions == [.cancel] }
    func offers(_ action: LinkAction) -> Bool {
        actions.contains(action) || question?.actions.contains(action) == true
    }
    var symbol: Symbol {
        if isActive { return .active }
        if position == .disconnected { return .disconnected }
        if tone == .inactive || (position == .connected && !showsResult) { return .unknown }
        return position == .connected ? .connected : .cut
    }

    /// One reading for the status item, window, accessibility description and notifications.
    /// No action taken here. The engine remains the authority on identity and permission.
    @MainActor static func read(_ model: AppModel, declined: UInt64? = nil) -> Self {
        let report = model.displayedConnectivity
        let checkedAt = model.systemPathIsLeading ? model.systemConnectivityCheckedAt : model.lastCheckedAt
        let stamp = report == nil ? nil : checkedAt.flatMap { $0 <= model.presentationDate ? $0 : nil }
        let fresh = stamp.map { !ConnectivityPresentation.expired($0, now: model.presentationDate) } ?? false
        let active = model.presentationStatus
        let online = fresh && report?.online == true
        let wifi = model.wifiRecovery
        let finding = wifi.status
        let name = model.panelNetworkName
        let auto = model.automaticLoginEnabled && model.hasSavedCredentials
        let busy = model.busy || model.systemPathIsChecking
        let readOnly = model.sessionReadOnly
        let canLogin = model.canAuthenticate && model.networkAvailable
        let stop: [LinkAction] = [.cancel]
        func show(_ title: String, _ text: String, _ actions: [LinkAction] = [], _ position: Position = .campus,
                  lift: CGFloat = 0, tone: Tone = .warning) -> Self {
            let working = busy && actions != stop
            // Rebuilding a local record needs no network. Preserve the action for reconnecting Wi-Fi.
            let offlineRepair = position == .disconnected && actions != stop && !busy && !readOnly
                && model.recoveryConfirmation?.repairsJournal == true
            let offered = offlineRepair ? [.repairJournal] + actions : actions
            return Self(title: title, subtitle: text, actions: working && !actions.isEmpty ? stop : offered,
                        position: position, lift: position == .connected ? 1 : lift,
                        tone: position == .connected ? .normal : tone, checking: working, paused: offlineRepair,
                        time: stamp, showsResult: fresh,
                        probing: working && active == "checking", attachment: model.networkEpochForPanel)
        }

        func suspended(_ value: Self) -> Self {
            var value = value
            value.paused = auto && model.pausedForAutomatic
            return value
        }
        func chooseArea(_ detail: String) -> Self {
            var value = show(SharedCopy.t("workspace.panel.offline"), SharedCopy.t("workspace.panel.pickArea"))
            value.question = Question(title: SharedCopy.t("workspace.panel.whichArea"), detail: detail, actions: [.teaching, .dormitory])
            return value
        }

        if finding == .searching && !readOnly {
            let targets = wifi.allowedNetworks.filter { wifi.selectedNetworkIDs.contains($0.id) }
            let detail = targets.count == 1 ? targets[0].displayName : SharedCopy.t("workspace.panel.findAllowed")
            return show(SharedCopy.t("workspace.panel.searching"), detail, stop, .disconnected)
        }
        if model.confirmingServiceAfterProbe && active == "discovering" {
            if online {
                return show(SharedCopy.t("workspace.panel.online"), SharedCopy.t("workspace.panel.verify"), [], .connected)
            }
            return show(SharedCopy.t("workspace.panel.discovering"), name, stop, .campus, tone: .inactive)
        }
        if model.networkDecisionPending {
            return show(SharedCopy.t("workspace.panel.discovering"), name, stop, online ? .connected : .campus, tone: .inactive)
        }
        if model.busy {
            let title = model.runningAutomaticOperation ? SharedCopy.t("workspace.panel.reconnecting") : SharedCopy.t("workspace.panel.loggingIn")
            switch active {
            case "checking" where model.recheckingFailedProbe && fresh && !online && report?.diagnosis == .portal:
                return show(SharedCopy.t("status.confirming.headline"), name, stop, lift: 0.06)
            case "discovering": return show(title, SharedCopy.t("workspace.panel.verify"), stop, lift: 0.34)
            case "loggingIn": return show(title, SharedCopy.t("workspace.panel.submit"), stop, lift: 0.64)
            case "verifying": return show(title, SharedCopy.t("workspace.panel.checking"), stop, lift: 0.9)
            default: break
            }
        }
        if !model.hasNetworkObservation {
            return show(SharedCopy.t("workspace.panel.identifying"), SharedCopy.t("workspace.panel.awaiting"), [], .network, lift: 0.5, tone: .inactive)
        }
        if !model.systemPathAvailable {
            let offline = SharedCopy.t("status.noNetwork.headline")
            if !readOnly {
                if wifi.preferencesUnreadable {
                    return show(offline, SharedCopy.t("wifiRecovery.unreadable"), [.account], .disconnected)
                }
                switch finding {
                case .systemConnectionRequired:
                    return show(SharedCopy.t("workspace.panel.secured"), SharedCopy.t("workspace.panel.connectManually"), [.wireless], .disconnected)
                case .permissionRequired where wifi.autoJoinEnabled && !wifi.allowedNetworks.isEmpty:
                    return show(SharedCopy.t("workspace.panel.hiddenSSID"), SharedCopy.t("workspace.panel.location"), [.location], .disconnected)
                case .wifiOff:
                    return show(SharedCopy.t("workspace.panel.radioOff"), SharedCopy.t("workspace.panel.radioPower"), [.wireless], .disconnected)
                case .noSelection, .paused:
                    let hint = finding == .paused && !auto ? SharedCopy.t("workspace.panel.findNeedsAuto") : wifi.displayStatus
                    return show(offline, hint, [.account], .disconnected)
                case .waiting, .failed:
                    let detail = finding == .failed ? SharedCopy.t("workspace.panel.failedFind") : wifi.displayStatus
                    return show(offline, detail, wifi.canRetrySelectedNetworks ? [.retryFind] : [.wireless], .disconnected)
                case .unavailable, .connectionUnclear:
                    return show(offline, wifi.displayStatus, [.wireless], .disconnected)
                case .connected, .joined, .poweredOn:
                    return show(SharedCopy.t("workspace.panel.identifying"), wifi.displayStatus, [.wireless], .disconnected, tone: .inactive)
                case .disabled where !wifi.allowedNetworks.isEmpty:
                    if wifi.selectedNetworkIDs.isEmpty {
                        return show(offline, SharedCopy.t("wifiRecovery.status.noSelection"), [.account], .disconnected)
                    }
                    if !wifi.canOfferSearch {
                        let hint = auto ? SharedCopy.t("wifiRecovery.status.paused") : SharedCopy.t("workspace.panel.findNeedsAuto")
                        return show(offline, hint, [.account], .disconnected)
                    }
                    return show(offline, SharedCopy.t("workspace.panel.attach"), [.find], .disconnected)
                default: break
                }
            }
            return show(offline, SharedCopy.t("workspace.panel.attach"), [.wireless], .disconnected)
        }
        if let error = model.manualNetworkReadError, !busy {
            return show(SharedCopy.t("workspace.panel.stale"), error, [.testAgain], .uncertain, tone: .inactive)
        }
        if model.recoveryWritePending && !busy {
            return show(SharedCopy.t("workspace.panel.storagePaused"), model.recoveryWriteMessage,
                        [.testAgain], online ? .connected : .uncertain)
        }
        if auto && !busy && !readOnly && model.recoveryJournalBlocked {
            let unavailable = SharedCopy.t("workspace.panel.journalUnavailable")
            guard model.canRepairRecoveryJournal else {
                return show(unavailable, SharedCopy.t("workspace.panel.journalAccess"), [.full],
                            online ? .connected : .uncertain)
            }
            return show(online ? SharedCopy.t("workspace.panel.online") : unavailable,
                        online ? unavailable : SharedCopy.t("workspace.panel.suspended"),
                        [.repairJournal], online ? .connected : .uncertain)
        }
        if model.needsLoginAfterRepair && !busy && !readOnly {
            let title = SharedCopy.t(online ? "workspace.panel.online" : "workspace.panel.journalReady")
            let position: Position = online ? .connected : .campus
            if !model.hasSavedCredentials || model.holds.contains(where: { $0.reason == .credentials }) {
                return show(title, SharedCopy.t("workspace.panel.changeCredentials"), [.update], position)
            }
            if model.holds.contains(where: { $0.reason == .uncertain }) {
                return show(title, SharedCopy.t("workspace.panel.sent"), [.full], position)
            }
            if online && model.lastInternetCheck.map({ model.hasBoundLoginPrompt($0.base) }) != true {
                return show(title, SharedCopy.t("workspace.panel.journalNext"), [], position)
            }
            if model.cooldownRemaining != nil {
                return show(title, SharedCopy.t("workspace.panel.journalWait"), [.full], position)
            }
            if model.entrySelectionNeeded {
                return chooseArea(SharedCopy.t("workspace.panel.choices"))
            }
            if active == "unconfirmed" || model.currentCampusRouting == .conflictingHints || !model.repairLoginAvailable || !canLogin {
                return show(title, SharedCopy.t("workspace.panel.journalCheck"), [.full], position)
            }
            return show(title, SharedCopy.t("workspace.panel.journalLogin"), [.login], position)
        }
        let hold = model.automaticPause?.reason
        let limited = model.automaticRecoveryState == .limited
        func rejectionActions() -> [LinkAction] {
            // Account correction remains the default. Only the engine can offer review of a specific hold.
            hold == .credentials && model.recoveryConfirmation?.repairsJournal == false ? [.resume, .update] : [.update]
        }
        if !busy && !readOnly && !online {
            if active == "security" || hold == .security {
                return suspended(show(SharedCopy.t("workspace.panel.stopped"), SharedCopy.t("workspace.panel.security"), [.full], tone: .danger))
            }
            if active == "uncertain" || hold == .uncertain || model.holds.contains(where: { $0.reason == .uncertain }) && model.engineStatus == "cancelled" {
                return suspended(show(SharedCopy.t("workspace.panel.uncertain"), SharedCopy.t("workspace.panel.sent"), [.full], lift: 0.5))
            }
            if active == "rejected" || hold == .credentials {
                return suspended(show(SharedCopy.t("status.rejected.headline"), SharedCopy.t("workspace.panel.rejection"), rejectionActions(), tone: .danger))
            }
        }
        guard fresh, let report else {
            let title = busy ? SharedCopy.t("status.checking.headline") : stamp == nil ? SharedCopy.t("status.idle.headline") : SharedCopy.t("workspace.panel.expired")
            // 过期结果仅作历史记录。
            let last = busy || stamp == nil ? name : SharedCopy.f(report?.online == true ? "workspace.panel.wasOnline" : "workspace.panel.wasOffline",
                                                                  ["time": PanelTime.ago(stamp ?? model.presentationDate, now: model.presentationDate)])
            return show(title, last, busy ? [] : [.check], .network, lift: 0.5, tone: .inactive)
        }
        if !busy && canLogin && (model.entrySelectionNeeded || model.currentCampusRouting == .conflictingHints) && !online {
            return chooseArea(model.entrySelectionNeeded ? SharedCopy.t("workspace.panel.choices") : SharedCopy.t("workspace.panel.conflict"))
        }
        if auto && !readOnly && !busy && !model.pausedForAutomatic && !limited,
           declined != model.networkEpochForPanel, !model.currentNetworkAuthorized,
           model.requiresNetworkConfirmation || active == "needsTrust",
           model.canTrustCurrentNetwork, model.shouldOfferRememberNetwork || model.sessionOnlyTrust,
           model.requiredCampusVerificationState == "confirmed" || active == "needsTrust" || report.diagnosis == .portal {
            var value = online ? show(SharedCopy.t("workspace.panel.online"), name, [], .connected)
                : show(SharedCopy.t("workspace.panel.offline"), SharedCopy.t("workspace.panel.maySignIn"))
            let namesake = wifi.allowedNetworks.contains { $0.displayName == name }
            value.question = Question(title: SharedCopy.f("workspace.panel.trustQuestion", ["name": name]),
                                      detail: SharedCopy.t(namesake ? "workspace.panel.sameName" : "workspace.panel.trustReason"),
                                      actions: model.canVerifyAndRememberNetwork ? [.deny, .once, .allow] : [.deny, .once])
            return value
        }
        if model.promptConfirmationPending && !busy && model.nextCheckAt != nil {
            return show(SharedCopy.t("status.confirming.headline"), name, lift: 0.06)
        }
        if online {
            let ok = SharedCopy.t("workspace.panel.online")
            if readOnly { return show(ok, SharedCopy.t("workspace.panel.readOnly"), [], .connected) }
            if auto && (model.pausedForAutomatic || limited) {
                if hold == .credentials || model.recoveryHold?.needsCredentialChange == true {
                    return suspended(show(ok, SharedCopy.t("workspace.panel.changeCredentials"), rejectionActions(), .connected))
                }
                let area = model.recoveryHold?.area?.title
                let text = limited ? (area.map { SharedCopy.f("workspace.panel.onlyArea", ["area": $0]) } ?? SharedCopy.t("workspace.panel.someSuspended"))
                    : SharedCopy.t(hold == .security ? "workspace.panel.heldSecurity" : hold == .uncertain ? "workspace.panel.heldUncertain" : "workspace.panel.heldOther")
                var value = show(ok, text, [.resume], .connected)
                value.paused = true
                return value
            }
            if model.systemPathIsLeading {
                var value = show(ok, SharedCopy.f("workspace.panel.pathNow", ["path": model.systemPhysicalLabel ?? name]), [], .connected)
                if let physical = model.lastInternetCheck?.base, !physical.online, model.hasSavedCredentials {
                    value.note = SharedCopy.f(physical.diagnosis == .portal ? "workspace.panel.notSignedIn" : "workspace.panel.noReply",
                                              ["name": model.authenticationTargetName ?? name])
                }
                return value
            }
            if model.offerForcedLogin, let login = PanelLoginOffer(model), login.force && !login.inMenu {
                return show(ok, SharedCopy.t("workspace.panel.cancelledOnline"), [.force], .connected)
            }
            // 单个基础探针失败仅在详情中显示。
            var missed: String?
            if !model.websiteConfigurationChanged, let check = model.lastInternetCheck, check.hasOnlyWebsiteIssues,
               let failed = check.websites.first(where: { $0.result.state != .accessible && $0.result.state != .cancelled }) {
                missed = failed.displayName + " " + failed.result.sharedTitle
            }
            return show(ok, missed ?? name, [], .connected)
        }
        let login: [LinkAction] = canLogin ? [model.hasSavedCredentials ? .login : .loginForm] : [.check]
        if readOnly { return show(SharedCopy.t("workspace.panel.offline"), SharedCopy.t("workspace.panel.readOnly"), [.check], .uncertain) }
        if active == "accepted" || (active != "coolingDown" && model.cooldownRemaining != nil && model.lastAttemptOutcome == .success) {
            return show(SharedCopy.t("workspace.panel.accepted"), model.nextCheckAt != nil ? SharedCopy.t("workspace.panel.cooldown") : SharedCopy.t("workspace.panel.checkLater"), [.check], lift: 0.82)
        }
        if active == "unavailable" || active == "unconfirmed" || model.campusDirectHelpSuggested {
            if model.campusDirectHelpSuggested || model.tunnelActive || model.systemProxyActive {
                return show(SharedCopy.t("workspace.panel.unconfirmed"), SharedCopy.t("workspace.panel.proxy"), [.direct], .network)
            }
            return show(SharedCopy.t("workspace.panel.unavailable"), SharedCopy.t("workspace.panel.needCampus"), canLogin ? [.retryLogin] : [.check], .network)
        }
        if active == "cancelled" { return show(SharedCopy.t("status.cancelled.headline"), name, [.check], .uncertain) }
        if active == "coolingDown" { return show(SharedCopy.t("workspace.panel.waiting"), SharedCopy.t("workspace.panel.duplicate"), [.check], lift: 0.5) }
        if report.diagnosis == .portal || active == "needsAccount" || active == "needsTrust" {
            if model.monitoringMode == .observe { return show(SharedCopy.t("workspace.panel.offline"), SharedCopy.t("workspace.panel.observe"), [.account]) }
            let hint = active == "needsAccount" ? "status.needsAccount.headline"
                : active == "needsTrust" ? "workspace.panel.trustReason" : "workspace.panel.maySignIn"
            return show(SharedCopy.t("workspace.panel.offline"), SharedCopy.t(hint), login)
        }
        if report.diagnosis == .incomplete { return show(SharedCopy.t("workspace.panel.incomplete"), name, [.testAgain], .uncertain) }
        let detail = report.diagnosis == .timeout ? name + SharedCopy.t("workspace.panel.timeout") : report.diagnosis.title
        return show(SharedCopy.t("workspace.panel.offline"), detail, [.testAgain], .uncertain)
    }
}

extension AppModel {
    var panelNetworkName: String { observedConnectionName ?? connectionKindTitle }
}

extension ConnectivityEndpointResult {
    var panelValue: String {
        if state == .notCompleted { return SharedCopy.t("dashboard.notWaited") }
        if state == .success, let ms = Self.displayMilliseconds(elapsed * 1_000) { return "\(ms) ms" }
        return state.title
    }
}
#endif
