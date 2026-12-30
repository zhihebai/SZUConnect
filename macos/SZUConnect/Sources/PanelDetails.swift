#if os(macOS)
import SwiftUI

extension View {
    /// AppKit caches a selectable field’s accessible value when SwiftUI reuses it.
    /// Keep the same field (and selection) until its actual content changes.
    func panelSelection(for text: String) -> some View {
        textSelection(.enabled).id(text).transition(.identity)
    }
}

struct PanelDetails: View {
    @ObservedObject var session: PanelSession
    @ObservedObject private var model: AppModel
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    private let split: Bool
    private let available: CGFloat

    init(session: PanelSession, available: CGFloat, split: Bool = false) {
        self.available = available
        self.session = session
        self.model = session.model
        self.split = split
    }

    var body: some View {
        // A status summary has a natural size. Only the history has a list
        // budget. Fit all rows first, even when the history is beside them.
        ViewThatFits(in: .vertical) {
            summary
            PanelScroll(limit: available, fill: true, bookmark: session.detailsScroll) { summary }
        }
        .frame(minHeight: min(available, (session.listHeight ?? 0) + (split ? 32 : 0)),
               maxHeight: available, alignment: .top)
    }

    private var summary: some View {
        VStack(alignment: .leading, spacing: 0) {
            PanelStationSection(session: session, stop: .link, title: linkTitle, fact: linkFact, mark: session.needsConnectionRetry || !model.systemPathAvailable ? .trouble : .fine,
                                open: shows(.link), fixed: split, toggle: { session.show(.link) }) { [self] in
                linkFacts
                if !session.needsConnectionRetry { networkActions }
            }
            PanelStationSection(session: session, stop: .campus, title: SharedCopy.t("workspace.panel.campus"), fact: campusFact, mark: campusMark,
                                open: shows(.campus), fixed: split, toggle: { session.show(.campus) }) { [self] in
                campusFacts
                campusActions
                if let message = model.memoryVerificationMessage, !model.networkDecisionPending &&
                    (!model.networkRemembered || model.campusVerificationDisplayState != "confirmed" || model.memoryWriteFailed) {
                    Text(message).panelFont(11).foregroundStyle(Color.panelMuted).panelFade().id(message)
                }
            }
            PanelStationSection(session: session, stop: .internet, title: SharedCopy.t("workspace.panel.internet"), fact: internetFact, mark: internetMark,
                                open: shows(.internet), fixed: split, toggle: { session.show(.internet) }) { [self] in
                comparison
                let times = checkTimes
                if !times.isEmpty {
                    Text(times)
                        .monospacedDigit().panelFont(11).foregroundStyle(Color.panelMuted)
                }
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        // Move all three headers in the same transaction, including the rows
        // whose own expansion state did not change.
        .animation(reduceMotion || split ? nil : PanelEase.move(PanelWindowMotion.panelDuration),
                   value: session.station)
        .padding(.top, 5).padding(.bottom, 7)
    }

    private func shows(_ station: PanelStation) -> Bool { split || session.station == station }

    private var linkTitle: String {
        guard model.systemPathAvailable else { return SharedCopy.t("workspace.panel.none") }
        return model.hasMultipleNetworkAttachments ? SharedCopy.t("workspace.panel.wiredAndWifi") : model.panelNetworkName
    }
    private var linkFact: String {
        if session.needsConnectionRetry { return SharedCopy.t("workspace.panel.identity") }
        guard model.systemPathAvailable else { return "" }
        return model.hasMultipleNetworkAttachments ? SharedCopy.t("workspace.panel.bothAttached")
            : model.connectionKindTitle + "，" + SharedCopy.t("workspace.panel.attached")
    }
    private var campusFact: String {
        switch model.campusVerificationDisplayState {
        case "checking": SharedCopy.t("workspace.panel.checkingService")
        case "confirmed": SharedCopy.t("workspace.panel.confirmed")
        case "unconfirmed": SharedCopy.t("workspace.panel.failedConfirm")
        default: SharedCopy.t("workspace.panel.unchecked")
        }
    }
    private var campusMark: PanelStationMark {
        switch model.campusVerificationDisplayState {
        case "confirmed": .fine
        case "unconfirmed": .trouble
        default: .unknown
        }
    }
    private var checkTimes: String {
        var parts = [String]()
        if let date = model.lastCheckedAt, let report = model.lastInternetCheck,
           !ConnectivityPresentation.expired(date, now: model.presentationDate) {
            parts.append(PanelTime.clock(date) + " " + report.base.mode.title)
        }
        if let date = model.nextCheckAt, date > model.presentationDate {
            parts.append(SharedCopy.t("workspace.panel.next") + " " + PanelTime.clock(date))
        }
        return parts.joined(separator: "，")
    }

    private var freshInternet: ConnectivityReport? {
        let stamp = model.systemPathIsLeading ? model.systemConnectivityCheckedAt : model.lastCheckedAt
        guard let stamp, !ConnectivityPresentation.expired(stamp, now: model.presentationDate) else { return nil }
        return model.displayedConnectivity
    }
    private var internetFact: String {
        guard let report = freshInternet else {
            return SharedCopy.t(model.displayedConnectivity == nil ? "env.internet.notChecked" : "workspace.panel.expired")
        }
        guard report.online else { return report.diagnosis.title }
        let fastest = [report.appleResult, report.microsoftResult].filter { $0.state == .success }.map(\.elapsed).min()
        return fastest.flatMap { ConnectivityEndpointResult.displayMilliseconds($0 * 1_000) }.map { "\($0) ms" }
            ?? SharedCopy.t("workspace.panel.online")
    }
    private var internetMark: PanelStationMark {
        guard let report = freshInternet else { return .unknown }
        return report.online ? .fine : .trouble
    }

    /// 仅在两列结果可直接比较时省略重复列。
    private var sameResults: Bool {
        guard !model.physicalConnectivityChecking, !model.systemConnectivityChecking,
              let a = model.lastCheckedAt, let b = model.systemConnectivityCheckedAt, abs(a.timeIntervalSince(b)) <= 60,
              !ConnectivityPresentation.expired(a, now: model.presentationDate),
              !ConnectivityPresentation.expired(b, now: model.presentationDate),
              !model.systemProxyActive, !model.tunnelActive, !model.hasMultipleNetworkAttachments, !model.systemPathIsLeading,
              let left = model.systemConnectivity, let right = model.lastInternetCheck?.base,
              left.mode == right.mode, model.lastInternetCheck?.websites.contains(where: { $0.result.strategy != .system }) != true else { return false }
        return left.appleResult.state == right.appleResult.state && left.microsoftResult.state == right.microsoftResult.state
    }

    @ViewBuilder private var comparison: some View {
        let physical = model.lastInternetCheck
        let left = model.systemConnectivity
        let right = physical?.base
        let same = sameResults
        Grid(alignment: .leading, horizontalSpacing: 9, verticalSpacing: 6) {
            GridRow {
                Color.clear.gridCellUnsizedAxes([.horizontal, .vertical])
                Text(SharedCopy.t("memory.current")).panelFont(11).foregroundStyle(Color.panelMuted).frame(maxWidth: .infinity, alignment: .leading)
                if !same {
                    Text(SharedCopy.t("env.physicalProbe")).panelFont(11).foregroundStyle(Color.panelMuted).frame(maxWidth: .infinity, alignment: .leading)
                }
            }
            result("Apple", left?.appleResult, right?.appleResult, single: same)
            result("Microsoft", left?.microsoftResult, right?.microsoftResult, single: same)
            if let physical, !model.websiteConfigurationChanged, physical.base.mode == .complete {
                ForEach(physical.websites, id: \.targetID) { entry in
                    let throughSystem = entry.result.strategy == .system
                    let text = Self.display(entry.result)
                    GridRow {
                        fieldName(entry.displayName)
                        Text(throughSystem || same ? text : "–").monospacedDigit().panelSelection(for: throughSystem || same ? text : "–")
                        if !same { Text(!throughSystem ? text : "–").monospacedDigit().panelSelection(for: !throughSystem ? text : "–") }
                    }
                }
            }
            if same {
                GridRow {
                    fieldName(SharedCopy.t("env.physicalProbe"))
                    Text(SharedCopy.t("workspace.panel.sameResult"))
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        // Own the identifier here, not on the native selectable text fields.
        // Applying labels to their wrappers can recurse during an AX query.
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("network.comparison")
        if model.websiteConfigurationChanged {
            Text(SharedCopy.t("workspace.panel.pendingTargets")).panelFont(11).foregroundStyle(Color.panelMuted)
        }
        let now = model.presentationDate
        if let p = model.systemConnectivityCheckedAt, let d = model.lastCheckedAt,
           abs(p.timeIntervalSince(d)) > 60 || ConnectivityPresentation.expired(p, now: now) || ConnectivityPresentation.expired(d, now: now) {
            Text(SharedCopy.f("workspace.panel.checkedAt", ["system": PanelTime.clock(p), "direct": PanelTime.clock(d)]))
                .monospacedDigit().panelFont(11).foregroundStyle(Color.panelMuted)
        } else if let date = model.lastCheckedAt ?? model.systemConnectivityCheckedAt, ConnectivityPresentation.expired(date, now: now) {
            Text(SharedCopy.t("workspace.panel.expired") + "　" + PanelTime.clock(date))
                .monospacedDigit().panelFont(11).foregroundStyle(Color.panelMuted)
        }
    }

    private func fieldName(_ text: String) -> some View {
        Text(text).lineLimit(1).minimumScaleFactor(0.8).truncationMode(.middle).help(text)
            .foregroundStyle(Color.panelMuted)
            .frame(minWidth: 64, maxWidth: 100, alignment: .leading)
    }

    private func result(_ label: String, _ system: ConnectivityEndpointResult?, _ physical: ConnectivityEndpointResult?, single: Bool) -> some View {
        GridRow {
            fieldName(label)
            value(system, pending: model.systemConnectivityChecking, column: SharedCopy.t("memory.current"))
            if !single { value(physical, pending: model.physicalConnectivityChecking, column: SharedCopy.t("env.physicalProbe")) }
        }
    }

    private func value(_ result: ConnectivityEndpointResult?, pending: Bool, column: String) -> some View {
        let text = result?.panelValue ?? (pending ? SharedCopy.t("dashboard.checking") : SharedCopy.t("env.internet.notChecked"))
        return Text(text).accessibilityLabel(Text(column + " " + text)).monospacedDigit().panelSelection(for: text)
            .foregroundStyle(result == nil || result?.state == .notCompleted ? Color.panelMuted : Color.panelInk)
    }

    private static func display(_ result: WebsiteProbeResult) -> String {
        if result.state == .accessible, let ms = ConnectivityEndpointResult.displayMilliseconds(result.elapsed * 1000) {
            return "\(ms) ms"
        }
        return result.sharedTitle
    }

    private var linkFacts: some View {
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 6) {
            let interfaces = model.connectedPhysicalLabels.count > 1
                ? model.connectedPhysicalLabels.joined(separator: "、") : NetworkNaming.display(model.interfaceSummary)
            fact(SharedCopy.t("nav.connection"), model.systemPathAvailable ? interfaces : SharedCopy.t("workspace.panel.none"))
            if model.hasMultipleNetworkAttachments {
                if let primary = model.systemPhysicalLabel { fact(SharedCopy.t("workspace.panel.primary"), primary) }
                if let target = model.authenticationTargetName { fact(SharedCopy.t("workspace.panel.loginPath"), target) }
            }
            fact(SharedCopy.t("workspace.panel.automatic"), authorization)
            fact(SharedCopy.t("workspace.panel.proxyLabel"), proxy)
            if model.physicalIdentificationNeeded && !model.systemPathAvailable {
                fact(SharedCopy.t("workspace.panel.identity"), model.physicalIdentificationDetail)
            }
            if session.needsConnectionRetry {
                let revision = model.networkRevision
                GridRow(alignment: .firstTextBaseline) {
                    Text(SharedCopy.t("workspace.panel.identity")).fixedSize().foregroundStyle(Color.panelMuted)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(session.connectionIssue).fixedSize(horizontal: false, vertical: true)
                        Button(SharedCopy.t(model.networkInformationRefreshing
                            ? "workspace.panel.identifying" : "workspace.panel.retryConnection")) {
                            session.retryConnection(revision: revision, split: split)
                        }
                        .buttonStyle(PanelButtonStyle())
                        .disabled(!session.canRetryConnection(split: split))
                        .accessibilityIdentifier("network.retryIdentification")
                    }
                }
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
    /// 服务核验与账号登录各自记录时间和结果。
    private var campusFacts: some View {
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 6) {
            fact(SharedCopy.t("workspace.panel.loginService"), Self.serviceText(model))
            fact(SharedCopy.t("workspace.panel.lastLogin"), Self.loginText(model.lastLoginObservation, now: model.presentationDate))
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
    private func fact(_ key: String, _ text: String) -> some View {
        GridRow(alignment: .firstTextBaseline) {
            Text(key).fixedSize().foregroundStyle(Color.panelMuted)
            Text(text).monospacedDigit().fixedSize(horizontal: false, vertical: true).panelSelection(for: text)
        }
    }
    private static func timed(_ date: Date, _ key: String, now: Date) -> String {
        let day = Calendar.current.isDate(date, inSameDayAs: now) ? "" : PanelTime.day(date, now: now) + " "
        return day + PanelTime.clock(date) + " " + SharedCopy.t(key)
    }
    static func serviceText(_ model: AppModel) -> String {
        let key: String
        switch model.campusVerificationDisplayState {
        case "checking": return SharedCopy.t("workspace.panel.checkingService")
        case "confirmed": key = "workspace.panel.confirmed"
        case "unconfirmed":
            switch model.lastDiscovery?.issue {
            case .tls: key = "workspace.panel.serviceTLS"
            case .dnsTimeout, .connection: key = "workspace.panel.serviceTimeout"
            default: key = "workspace.panel.failedConfirm"
            }
        default: return SharedCopy.t("workspace.panel.unchecked")
        }
        guard let date = model.campusServiceCheckedAt else { return SharedCopy.t(key) }
        return timed(date, key, now: model.presentationDate)
    }
    static func loginText(_ observation: AppModel.LoginObservation?, now: Date) -> String {
        switch observation {
        case nil: return SharedCopy.t("workspace.panel.noneSaved")
        case .notSubmitted(let date): return timed(date, "workspace.panel.loginUnsent", now: now)
        case .finished(let date, let result):
            let key = switch result {
            case .success: "workspace.panel.loginOK"
            case .rejected, .invalidCredentials: "workspace.panel.loginRefused"
            case .security: "workspace.loginSecurity"
            case .unavailable, .challengeRefused: "workspace.panel.loginUnsent"
            case .uncertain, .cancelled: "workspace.panel.loginUnknown"
            }
            return timed(date, key, now: now)
        }
    }
    private var authorization: String {
        if model.sessionReadOnly { return SharedCopy.t("workspace.panel.readOnly") }
        if !session.enabled { return SharedCopy.t("workspace.panel.disabled") }
        if model.pausedForAutomatic { return SharedCopy.t("auto.paused.chip") }
        if model.networkRemembered && !model.needsNetworkMemoryUpdate { return SharedCopy.t("workspace.panel.allowed") }
        if model.currentNetworkAuthorized { return SharedCopy.t("workspace.panel.once") }
        if model.requiresNetworkConfirmation { return SharedCopy.t("workspace.panel.notAllowed") }
        return SharedCopy.t("workspace.panel.onlyCampus")
    }
    private var proxy: String {
        var labels = [String]()
        if model.systemProxyActive { labels.append(SharedCopy.t("env.layer.proxy")) }
        if model.tunnelActive { labels.append(SharedCopy.t("workspace.panel.tunnel")) }
        return labels.isEmpty ? model.systemProxyState == nil ? SharedCopy.t("workspace.panel.unknown") : SharedCopy.t("env.tunnel.notDetected") : labels.joined(separator: "、")
    }

    @ViewBuilder private var networkActions: some View {
        let id = model.networkRevision
        let menu = options(revision: id)
        let mayRemember = !model.sessionReadOnly && model.shouldOfferRememberNetwork && model.canVerifyAndRememberNetwork
        let mayTrust = !model.sessionReadOnly && !model.currentNetworkAuthorized && model.canTrustCurrentNetwork
            && (!model.networkRemembered || model.needsNetworkMemoryUpdate)
        if mayRemember || mayTrust || !menu.isEmpty {
            FlowLayout(spacing: 6) {
                if mayRemember {
                    Button(SharedCopy.t("workspace.panel.permit")) {
                        guard session.visible, id == model.networkRevision, model.canVerifyAndRememberNetwork else { return }
                        model.verifyAndRememberCurrentNetwork()
                    }.accessibilityIdentifier("campus.remember")
                }
                if mayTrust {
                    Button(SharedCopy.t("workspace.panel.once")) {
                        guard session.visible, id == model.networkRevision, model.canTrustCurrentNetwork else { return }
                        model.authorizeCurrentNetwork()
                    }.disabled(!session.mayEdit).accessibilityIdentifier("campus.once")
                }
                if !menu.isEmpty {
                    PanelMenuButton(SharedCopy.t("workspace.panel.connectionActions"), .icon(.more, height: 22), options: menu)
                        .disabled(model.busy || model.networkInformationRefreshing)
                        .accessibilityLabel(SharedCopy.t("workspace.panel.connectionActions"))
                }
            }
            .buttonStyle(PanelButtonStyle())
        }
    }

    private var campusActions: some View {
        let id = model.networkRevision
        let login = PanelLoginOffer(model)
        let canLogin = login != nil && session.mayEdit && !session.draft.dirty(model)
        return FlowLayout(spacing: 6) {
            if !model.sessionReadOnly, !model.hasMultipleNetworkAttachments,
               model.canVerifyCurrentCampusService || model.networkRemembered && !model.needsNetworkMemoryUpdate {
                Button(SharedCopy.t("workspace.panel.verifyAction")) {
                    guard session.visible, id == model.networkRevision, model.canVerifyCurrentCampusService else { return }
                    model.verifyCurrentCampusService()
                }
                .disabled(!model.canVerifyCurrentCampusService)
                .accessibilityIdentifier("campus.verify")
            }
            if let login, !login.inMenu {
                Button(login.label) { session.confirmLogin(login) }
                    .disabled(!canLogin).accessibilityIdentifier("network.login")
            }
            Button(SharedCopy.t("workspace.panel.direct")) { session.owner?.openPreferences(.probe, direct: true) }
                .accessibilityIdentifier("network.direct")
            if let login, login.inMenu {
                PanelMenuButton(SharedCopy.t("workspace.panel.connectionActions"), .icon(.more, height: 22),
                                options: [PanelOption(login.label, enabled: canLogin) { session.confirmLogin(login) }])
                    .disabled(model.busy || model.networkInformationRefreshing)
            }
        }
        .buttonStyle(PanelButtonStyle())
    }

    private func options(revision: UInt) -> [PanelOption] {
        var items = [PanelOption]()
        if let trust = model.sessionTrust {
            items.append(PanelOption(SharedCopy.t("workspace.panel.revoke"), enabled: session.canRevoke(trust)) {
                guard let approval = session.revokeApproval(trust) else { return }
                session.owner?.confirm(title: SharedCopy.t("workspace.panel.revokeTitle"),
                    detail: SharedCopy.t(trust.remembered ? "workspace.panel.revokeKnown" : "workspace.panel.revokeOnce"),
                    action: SharedCopy.t("workspace.panel.revokeAction"), destructive: true, completion: approval)
            })
        }
        if model.networkRemembered && !model.sessionReadOnly {
            items.append(PanelOption(SharedCopy.t("workspace.panel.forgetNetwork")) {
                session.owner?.confirm(title: SharedCopy.t("workspace.panel.forgetTitle"), detail: SharedCopy.t("workspace.panel.forgetDetail"),
                                       action: SharedCopy.t("workspace.panel.forget"), destructive: true) {
                    guard revision == model.networkRevision, session.mayEdit, model.networkRemembered else { return }
                    model.forgetCurrentNetwork()
                }
            })
        }
        return items
    }
}

/// 连接线与详情共用的选中项。
enum PanelStation: String, CaseIterable { case link, campus, internet }

enum PanelStationMark { case fine, trouble, unknown }

extension LinkPresentation {
    var suspect: PanelStation {
        switch position {
        case .disconnected: .link
        case .network, .campus: .campus
        case .connected, .uncertain: .internet
        }
    }
}

/// 浮窗关闭期间确认恢复的次数及最近一次恢复时间。
struct PanelReceipt: Equatable {
    let at: Date
    let count: Int
    var text: String {
        count > 1 ? SharedCopy.f("workspace.panel.recoveredMany", ["count": String(count)])
            : SharedCopy.f("workspace.panel.recovered", ["time": PanelTime.clock(at)])
    }
}

private struct PanelStationSection<Content: View>: View {
    let session: PanelSession
    let stop: WalkStop
    let title: String
    let fact: String
    let mark: PanelStationMark
    let open: Bool
    let fixed: Bool
    let toggle: () -> Void
    @ViewBuilder let content: () -> Content
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            if fixed {
                heading.accessibilityElement(children: .combine).accessibilityAddTraits(.isHeader)
            } else {
                Button(action: toggle) { heading }
                    .buttonStyle(FlatControl(radius: 5))
                    .accessibilityLabel(title + " " + fact)
                    .accessibilityAddTraits(open ? .isSelected : [])
            }
            // Keep a stable clipping boundary while rows move. Remove the old
            // controls immediately so neither their text nor their actions linger.
            VStack(alignment: .leading, spacing: 0) {
                if open {
                    VStack(alignment: .leading, spacing: 9, content: content)
                        .padding(.leading, 31).padding(.trailing, 16).padding(.top, 2).padding(.bottom, 9)
                        .fixedSize(horizontal: false, vertical: true)
                        .panelFade(0.24)
                        .transition(.identity)
                }
            }
            .frame(maxWidth: .infinity, alignment: .topLeading)
            .clipped()
            .geometryGroup()
        }
        .geometryGroup()
    }

    private var heading: some View {
        HStack(spacing: 9) {
            dot.frame(width: 6, height: 6)
            Text(title).panelFont(12, weight: open ? .semibold : .regular)
                .foregroundStyle(Color.panelInk).lineLimit(1).truncationMode(.middle).help(title)
            Spacer(minLength: 8)
            Text(fact).panelFont(12).monospacedDigit().lineLimit(1)
                .foregroundStyle(mark == .trouble ? Color.token("panelOrange") : Color.panelMuted)
            if !fixed {
                PanelIcon(.right, size: 8).foregroundStyle(Color.panelFaint)
                    .rotationEffect(.degrees(open ? 90 : 0))
                    .animation(reduceMotion ? nil : PanelEase.move(0.2), value: open)
            }
        }
        .annotate(stop, session)
        .padding(.horizontal, 16)
        .frame(minHeight: 28)
        .geometryGroup()
        .contentShape(Rectangle())
    }

    @ViewBuilder private var dot: some View {
        switch mark {
        case .fine: Circle().fill(Color.panelInk)
        case .trouble: Circle().fill(Color.token("panelOrange"))
        case .unknown: Circle().strokeBorder(Color.panelFaint, lineWidth: 1.25)
        }
    }
}
#endif
