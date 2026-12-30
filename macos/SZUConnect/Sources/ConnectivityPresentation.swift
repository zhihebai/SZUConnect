import Foundation

/// One rendering contract for the menu, window and guide. A result is a
/// timestamped observation, never an authorization or a login receipt.
struct ConnectivityPresentation: Equatable {
    enum Action: String {
        case check, login, partialLogin, forceLogin, cancel, resume, trust, account, area, network
        var title: String {
            switch self {
            case .trust: SharedCopy.t("setup.memory.action")
            case .account: SharedCopy.t("action.editAccount")
            case .area: SharedCopy.t("account.areaTitle")
            case .network: SharedCopy.t("action.viewNetwork")
            default: SharedCopy.t("action." + rawValue)
            }
        }
        var symbol: String {
            switch self {
            case .check: "arrow.clockwise"
            case .login, .forceLogin, .partialLogin: "rectangle.portrait.and.arrow.right"
            case .cancel: "xmark"
            case .resume: "play.fill"
            case .trust: "checkmark.shield"
            case .account: "person"
            case .area, .network: "network"
            }
        }
    }

    // Identical labels on two networks do not authorize the same operation.
    private let network: UInt
    private let result: UInt64
    private let actionRevision: UInt64

    func matchesRevision(_ current: Self) -> Bool {
        network == current.network && result == current.result && actionRevision == current.actionRevision
    }

    func allows(_ value: Action, primary isPrimary: Bool, current: Self) -> Bool {
        matchesRevision(current) && (isPrimary ? primary : secondary) == value && (isPrimary ? current.primary : current.secondary) == value
    }

    let headline: String
    let tone: String
    let detail: String?
    let attachment: String?
    let accessSymbol: String
    let savedLabel: String?
    let recovery: String
    let recoveryTone: String
    let nextCheck: String?
    let timestamp: Date?
    let probeLabel: String?
    let primary: Action?
    let secondary: Action?
    let busy: Bool
    let outdated: Bool
    let setup: ConnectionSetupProgress

    // Five minutes is the longest routine retry interval. After this point
    // label the last result as historical even when manual checks are selected.
    static let lifetime = InternetCheckReport.lifetime
    static func expired(_ date: Date, now: Date) -> Bool {
        InternetCheckReport.expired(date, now: now)
    }

    @MainActor init(_ model: AppModel) {
        network = model.networkRevision
        result = model.connectivityResultRevision
        actionRevision = model.manualActionRevision
        let p = model.presentation
        let readiness = model.readiness
        let observation = model.displayedConnectivity
        let checked = model.systemPathIsLeading ? model.systemConnectivityCheckedAt : model.lastCheckedAt
        let time = model.presentationDate
        let status = model.presentationStatus
        let running = model.isForegroundBusy || model.systemPathIsChecking || (model.busy && !model.canStartManualCheck)
        busy = running
        setup = ConnectionSetupProgress(networkAvailable: model.networkAvailable, hasNetworkMemory: model.recoverySetupHasNetwork,
            accountSaved: model.hasSavedCredentials && !model.hasUnsavedCredentialChanges, automatic: model.autoReconnect)
        let latest = observation == nil ? nil : checked
        timestamp = latest
        let stale = latest.map { Self.expired($0, now: time) } ?? false
        outdated = stale
        if let stamp = latest, let result = observation {
            let clock = stamp.formatted(date: Calendar.current.isDate(stamp, inSameDayAs: time) ? .omitted : .abbreviated, time: .standard)
            probeLabel = SharedCopy.f("workspace.path", [
                "path": SharedCopy.t(model.systemPathIsLeading ? "env.systemProbe" : "env.physicalProbe"),
                "mode": result.mode.title, "time": clock
            ])
        } else {
            probeLabel = nil
        }

        let kind = model.connectionKindTitle
        savedLabel = model.currentRememberedNetworkID.flatMap { model.networkLabels.entries[$0]?.displayName }
        if model.networkAvailable {
            if let name = savedLabel, !name.isEmpty {
                attachment = kind + " " + name
            } else if model.hasMultipleNetworkAttachments {
                attachment = NetworkNaming.human(model.interfaceSummary).title
            } else {
                attachment = kind
            }
        } else {
            attachment = model.systemPathIsLeading ? SharedCopy.t("env.systemProbe") : nil
        }
        accessSymbol = model.hasMultipleNetworkAttachments ? "network"
            : kind == SharedCopy.t("env.access.wifi") ? "wifi"
            : kind == SharedCopy.t("env.access.ethernet") ? "cable.connector" : "network"

        if model.sessionReadOnly {
            recovery = SharedCopy.t("auto.readOnly.chip")
            recoveryTone = "neutral"
        } else if !model.autoReconnect {
            recovery = SharedCopy.t(model.monitoringMode == .manual ? "workspace.manual" : "workspace.observe")
            recoveryTone = "neutral"
        } else if model.automaticRecoveryState == .coolingDown || model.automaticRecoveryState == .limited {
            recovery = SharedCopy.t(p.chip)
            recoveryTone = p.chipTone
        } else {
            recovery = SharedCopy.t(readiness.title)
            recoveryTone = readiness.tone
        }
        nextCheck = model.scheduledCheckTime

        var title = SharedCopy.t(p.headline)
        var note: String? = SharedCopy.t(p.detail)
        var tone = p.tone
        var first = p.primary.flatMap(Action.init(rawValue:))
        var second = p.secondary.flatMap(Action.init(rawValue:))
        if running {
            first = .cancel
            second = nil
            if model.networkDecisionPending {
                title = SharedCopy.t("memory.verification.checking")
                note = nil
                tone = "busy"
            }
        } else if stale && (["online", "offline", "idle"].contains(status) || model.systemPathIsLeading) {
            title = SharedCopy.t("workspace.expired")
            note = SharedCopy.t("workspace.expiredNote")
            tone = "neutral"
            first = .check
            second = nil
        } else if p.headline == "internet.allPassed.title" || p.headline == "internet.basicPassed.title" {
            title = SharedCopy.t(p.headline == "internet.allPassed.title" ? "workspace.now" : "workspace.basePassed")
            note = p.detail == "internet.quickSkips" ? SharedCopy.t(p.detail) : nil
        } else if p.headline == "internet.unavailable.title" {
            if model.lastDiagnosis == .portal {
                title = SharedCopy.t("status.portal.headline")
                note = SharedCopy.t("workspace.redirect")
            } else {
                title = SharedCopy.t("workspace.unavailable")
                note = SharedCopy.t(model.lastDiagnosis == .timeout ? "workspace.timeout" : p.detail)
                if first == .login || first == .account { swap(&first, &second) }
            }
        } else if status == "confirming" {
            // The scheduler already owns the retry. No second submission is implied.
            first = .check
            second = p.primary == "login" ? .login : nil
        }
        if first == nil { first = second; second = nil }
        if first == second { second = nil }
        headline = title
        self.tone = tone
        detail = note
        primary = first
        secondary = second
    }
}

/// A drawing of the current observation. Never used as evidence by the engine.
struct ConnectionRoute {
    enum Stop: Int, CaseIterable { case device, access, campus, web }
    enum Point { case connected, unknown, caution, rejected, checking, done, past }
    enum Segment { case solid, broken, unknown, past }
    struct Station: Identifiable {
        let id: Stop
        let name: String
        let fact: String
        let point: Point
        let leg: Segment
    }
    struct Reading: Identifiable {
        let id, name, result: String
        let warning: Bool
    }
    let stations: [Station]
    let readings: [Reading]
    let explanation: String
    let split: Bool
    let after: String
    let headline: String

    @MainActor init(_ model: AppModel, _ snapshot: ConnectivityPresentation) {
        let t = SharedCopy.t
        let report = model.displayedConnectivity
        let connected = model.networkAvailable
        let old = snapshot.outdated || model.websiteConfigurationChanged
        let reachable = report?.online == true
        let portal = connected && !old && !reachable && report?.diagnosis == .portal
        let direct = model.lastInternetCheck
        let state = model.campusVerificationDisplayState
        let dual = model.systemPathIsLeading && direct != nil
        split = dual
        let path: Segment = old ? .past : .solid
        let ok = state == "confirmed"
        var campus = t(ok ? "workspace.routeSaved" : "workspace.routeUnverified")
        var point: Point = ok ? .connected : .unknown
        if !connected {
            campus = t("workspace.routeLater")
            point = .unknown
        } else if state == "checking" {
            campus = t("campus.verify.checking")
            point = .checking
        } else if model.entrySelectionNeeded {
            campus = t("workspace.routeLoginArea")
            point = .caution
        } else if model.presentationStatus == "rejected" || model.presentation.banner?.key == "banner.loginRejected" {
            campus = t("workspace.routeDenied")
            point = .rejected
        } else if model.presentationStatus == "uncertain" || model.pauseReasonKey == "uncertain" {
            campus = t("workspace.routeMaybe")
            point = .caution
        } else if portal {
            campus = t(ok ? "workspace.routeVerifiedPortal" : "workspace.routePortal")
            point = .caution
        } else if state == "unconfirmed" {
            campus = t("workspace.serviceWarning")
            point = .caution
        }
        let device = [model.systemProxyActive ? t("workspace.routeSystem") : nil,
                      model.tunnelActive ? t("workspace.routeTunnel") : nil].compactMap { $0 }.joined(separator: "，")
        let accessName = model.authenticationTargetName ?? snapshot.savedLabel ?? ""
        let kind = model.connectionKindTitle
        let name = connected ? (model.hasMultipleNetworkAttachments ? NetworkNaming.human(model.interfaceSummary).title :
            (accessName.isEmpty ? kind : accessName)) : t("workspace.routeLink")
        let link = !connected ? t("workspace.routeNone") : model.hasMultipleNetworkAttachments ?
            (model.systemPhysicalLabel.map { t("workspace.routePrimary") + " " + $0 } ?? t("workspace.routeConnected")) :
            (name == kind ? "" : kind + "，") + t(model.networkRemembered ? "workspace.routeKnown" :
                model.sessionOnlyTrust ? "workspace.routeOnce" : "workspace.routeConnected")
        var web = report?.resultTitle ?? t(connected ? "workspace.routeNoResult" : "workspace.routeNoWeb")
        if model.websiteConfigurationChanged { web = t("workspace.routeSitesChanged") }
        else if snapshot.outdated { web = t("workspace.routeBefore") + "：" + web }
        else if dual { web = t("env.systemOnline.title") }
        else if direct?.verdict == .partial { web = t("internet.partial.title") }
        else if report?.online == true { web = t(report?.mode == .quick ? "workspace.routeQuick" : "workspace.routeFull") }
        if snapshot.busy && report == nil { web = t("dashboard.checking") }
        let webPoint: Point = snapshot.busy ? .checking : old ? (reachable ? .past : .unknown) :
            reachable ? .done : (portal || report == nil || !connected ? .unknown : .caution)
        stations = [
            Station(id: .device, name: t("workspace.routeMac"), fact: device, point: .connected, leg: connected ? .solid : .broken),
            Station(id: .access, name: name, fact: link, point: connected ? .connected : .unknown,
                    leg: connected && ok ? .solid : .unknown),
            Station(id: .campus, name: t("workspace.routeCampus"), fact: campus, point: point,
                    leg: dual ? .broken : reachable ? path : (portal || point == .rejected ? .broken : .unknown)),
            Station(id: .web, name: t("workspace.routeWeb"), fact: web, point: webPoint, leg: reachable ? path : .unknown)
        ]
        func reading(_ id: String, _ value: ConnectivityEndpointResult?) -> Reading {
            let skipped = value?.state == .notCompleted
            return Reading(id: id, name: t("records.detail." + id),
                result: skipped ? t("dashboard.notWaited") : value?.summary ?? t("compat.result.notRun"),
                warning: value != nil && !skipped && value?.succeeded == false && value?.state != .cancelled)
        }
        var tests = [reading("apple", report?.appleResult), reading("microsoft", report?.microsoftResult)]
        if !dual && !model.websiteConfigurationChanged, let direct, direct.base.mode == .complete {
            for site in direct.websites {
                guard let item = model.customWebsiteTargets.first(where: { $0.id == site.targetID && $0.enabled }) else { continue }
                tests.append(Reading(id: item.id, name: item.displayName, result: site.result.title, warning: site.result.state != .accessible))
            }
        }
        readings = tests
        let ordinary = !snapshot.busy && !old && connected && reachable &&
            (snapshot.tone == "success" || model.presentationStatus == "online" && direct?.verdict == .partial)
        headline = ordinary ? t("workspace.now") : (portal && model.presentation.headline == "internet.unavailable.title" && !snapshot.busy ?
            t("workspace.routeFailed") : snapshot.headline)
        if ordinary {
            if dual { explanation = t("workspace.routeSame") }
            else if direct?.verdict == .partial { explanation = t("workspace.routePartial") }
            else if model.sessionReadOnly { explanation = t("settings.readOnlyLaunch") }
            else if !model.hasSavedCredentials { explanation = t("workspace.routeAccount") }
            else if model.pausedForAutomatic { explanation = t("ready.title.paused") }
            else if !model.autoReconnect { explanation = t("workspace.routeGuest") }
            else if snapshot.recoveryTone == "success" { explanation = t("workspace.routeReady") }
            else { explanation = snapshot.detail ?? snapshot.probeLabel ?? campus }
        } else { explanation = snapshot.detail ?? snapshot.probeLabel ?? "" }
        if let banner = model.presentation.banner, !["banner.readOnly","banner.awaitingProof"].contains(banner.key) {
            after = t(banner.key + ".detail")
        } else if model.sessionReadOnly || model.pausedForAutomatic || !model.autoReconnect {
            after = snapshot.nextCheck ?? t("workspace.routeOff")
        } else if model.entrySelectionNeeded { after = t("workspace.routeLoginArea") }
        else if !model.hasSavedCredentials || model.hasUnsavedCredentialChanges { after = t(model.hasSavedCredentials ? "account.unsaved" : "workspace.routeAccount") }
        else if !ok && connected && model.networkRemembered { after = t(model.campusVerificationHintKey) }
        else { after = snapshot.nextCheck ?? t("workspace.routeRetry") }
    }
}
