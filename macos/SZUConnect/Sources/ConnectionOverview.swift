#if os(iOS)
import SwiftUI

struct CurrentConnection<Content: View>: View {
    @EnvironmentObject private var model: AppModel
    @State private var refresh = false
    @ViewBuilder let content: (ConnectivityPresentation) -> Content

    var body: some View {
        let _ = refresh
        let snapshot = ConnectivityPresentation(model)
        content(snapshot)
            .task(id: snapshot.timestamp) {
                guard let stamp = snapshot.timestamp, !snapshot.outdated else { return }
                let remaining = stamp.addingTimeInterval(ConnectivityPresentation.lifetime).timeIntervalSince(model.presentationDate)
                guard remaining > 0, remaining <= ConnectivityPresentation.lifetime else { return }
                do { try await Task.sleep(for: .seconds(remaining), tolerance: .seconds(1)) }
                catch { return }
                if !Task.isCancelled { refresh.toggle() }
            }
    }
}

/// Recheck the displayed action before handling a tap after a network change.
struct ConnectionActions: View {
    @EnvironmentObject private var model: AppModel
    let snapshot: ConnectivityPresentation
    let open: (DashboardDestination) -> Void
    var allowReturn = false
    @State private var confirmation: AppModel.ForcedLoginConfirmation?
    typealias Action = ConnectivityPresentation.Action
    var insideCampus = false
    private func hidden(_ action: Action) -> Bool {
        action == .forceLogin || action == .partialLogin ||
            (action == .login && snapshot.secondary == .login)
    }
    var body: some View {
        HStack(spacing: 8) {
            if let first = snapshot.primary, first != .check, hidden(first) == insideCampus {
                action(first, primary: true)
            }
            if let second = snapshot.secondary, second != .check, hidden(second) == insideCampus,
               insideCampus || second != .network {
                action(second, primary: false)
            }
            if !insideCampus && !snapshot.busy && model.networkAvailable &&
                (snapshot.primary == .check || snapshot.secondary == .check || model.canStartManualCheck) {
                let prominent = snapshot.primary == .check && snapshot.tone != "success"
                HStack(spacing: 0) {
                    Button {
                        guard model.canStartManualCheck, snapshot.matchesRevision(ConnectivityPresentation(model)) else { return }
                        model.checkConnection()
                    } label: {
                        Text(model.probeMode.title).font(.body.weight(.medium)).fixedSize()
                            .padding(.horizontal, 12).frame(minHeight: 30).contentShape(Rectangle())
                    }.buttonStyle(.plain).accessibilityIdentifier("connection.check")
                    .modifier(CheckShortcut(enabled: allowReturn && snapshot.primary == .check))
                    Rectangle().fill(.primary.opacity(0.22)).frame(width: 1, height: 19)
                    Menu {
                        Picker(SharedCopy.t("probe.label"), selection: Binding(get: { model.probeMode }, set: model.setProbeMode)) {
                            ForEach(ConnectivityProbeMode.allCases) { Text($0.title).tag($0) }
                        }.pickerStyle(.inline)
                    } label: {
                        Image(systemName: "chevron.down").font(.caption.bold()).frame(width: 28, height: 30).contentShape(Rectangle())
                    }
                    .tint(prominent ? .white : Color.token("accent"))
                    .fixedSize().accessibilityIdentifier("connection.probeMode")
                    .accessibilityLabel(SharedCopy.t("probe.label")).accessibilityValue(model.probeMode.title)
                    .help(SharedCopy.t("workspace.probeHint"))
                }
                .foregroundStyle(prominent ? Color.white : Color.token("textPrimary"))
                .background(prominent ? Color.token("routeInk") : Color.token("surfaceMuted"), in: RoundedRectangle(cornerRadius: 8))
                .overlay(RoundedRectangle(cornerRadius: 8).stroke(.primary.opacity(0.10)))
                .disabled(!model.canStartManualCheck)
            }
        }
        .fixedSize()
        .modifier(PartialLoginWarning(confirmation: $confirmation))
        .onDisappear { confirmation = nil }
    }
    @ViewBuilder private func action(_ value: Action, primary: Bool) -> some View {
        let control = Button {
            let live = ConnectivityPresentation(model)
            guard !model.isMaintaining, snapshot.allows(value, primary: primary, current: live) else { return }
            switch value {
            case .check: model.checkConnection()
            case .login, .partialLogin: model.connect()
            case .forceLogin: confirmation = model.forcedLoginConfirmation()
            case .cancel: model.cancelCurrentOperation()
            case .resume: model.resumeAutomaticRecovery()
            case .trust: open(.recovery)
            case .account, .area: open(.account)
            case .network: open(.network)
            }
        } label: {
            Label(value.title, systemImage: value.symbol)
                .font(.body.weight(primary ? .semibold : .regular)).fixedSize()
        }
        .disabled(value == .check && !model.canStartManualCheck)
        .controlSize(.large)
        .accessibilityIdentifier("connection." + value.rawValue)
        if primary {
            if allowReturn && (value == .check || value == .account || value == .network) {
                control.buttonStyle(.borderedProminent).keyboardShortcut(.defaultAction)
            } else {
                control.buttonStyle(.borderedProminent)
            }
        } else {
            control.buttonStyle(.bordered)
        }
    }
}

private struct CheckShortcut: ViewModifier {
    let enabled: Bool
    @ViewBuilder func body(content: Content) -> some View {
        if enabled { content.keyboardShortcut(.defaultAction) }
        else { content }
    }
}

struct RouteDot: View {
    let point: ConnectionRoute.Point
    var branch = false
    var body: some View {
        let blue = Color.token(branch ? "routeOther" : "route")
        let old = Color.token("routeOld")
        ZStack {
            switch point {
            case .unknown, .connected:
                Circle().fill(Color.token("surface")).overlay(Circle().strokeBorder(point == .unknown ?
                    Color.token("routeDots") : blue, lineWidth: point == .unknown ? 3 : 4.2)).frame(width: 19, height: 19)
            case .checking:
                ProgressView().controlSize(.small).padding(3).background(Color.token("surface"), in: Circle())
            case .done, .past:
                Circle().fill(point == .past ? old : blue)
                Image(systemName: "checkmark").font(.system(size: 12, weight: .heavy)).foregroundStyle(Color.token("surface"))
            case .caution, .rejected:
                Circle().fill(Color.token(point == .rejected ? "routeRed" : "routeAmber"))
                Image(systemName: point == .rejected ? "xmark" : "exclamationmark")
                    .font(.system(size: 13, weight: .heavy)).foregroundStyle(Color.token("routeMark"))
            }
        }.frame(width: 22, height: 22).accessibilityHidden(true)
    }
}

struct RouteLeg: View {
    let leg: ConnectionRoute.Segment
    var rejected = false
    var branch = false
    var body: some View {
        Canvas { context, size in
            let length = size.height
            let ink = Color.token(branch ? "routeOther" : "route")
            func p(_ y: CGFloat, _ delta: CGFloat = 0) -> CGPoint {
                CGPoint(x: size.width / 2 + delta, y: y)
            }
            func stroke(_ a: CGPoint, _ b: CGPoint, _ color: Color, _ width: CGFloat, dots: Bool = false) {
                var path = Path()
                path.move(to: a)
                path.addLine(to: b)
                context.stroke(path, with: .color(color), style: StrokeStyle(lineWidth: width,
                    lineCap: dots ? .round : .butt, dash: dots ? [0.1, 9] : []))
            }
            let thickness: CGFloat = 6
            switch leg {
            case .solid, .past:
                stroke(p(0), p(length), leg == .past ? Color.token("routeOld") : ink, thickness)
            case .unknown:
                stroke(p(0), p(length), .token("routeDots"), 4.6, dots: true)
            case .broken:
                let mid = length / 2 - 3
                stroke(p(0), p(mid), ink, thickness)
                stroke(p(mid, -8), p(mid, 8), .token(rejected ? "routeRed" : "routeAmber"), 4)
                stroke(p(mid + 12), p(length), .token("routeDots"), 4.6, dots: true)
            }
        }.accessibilityHidden(true)
    }
}

struct RouteFooter: View {
    @EnvironmentObject private var model: AppModel
    let snapshot: ConnectivityPresentation
    let route: ConnectionRoute
    let open: (DashboardDestination) -> Void
    var body: some View {
        let warning = ["warning", "danger"].contains(snapshot.recoveryTone)
        let ready = model.autoReconnect && model.hasSavedCredentials && !model.sessionReadOnly &&
            !model.hasUnsavedCredentialChanges && (!warning || model.pausedForAutomatic)
        HStack(spacing: 14) {
            Button { open(.recovery) } label: {
                VStack(alignment: .leading, spacing: 4) {
                    HStack(spacing: 7) {
                        Image(systemName: "arrow.triangle.2.circlepath")
                            .foregroundStyle(warning ? Color.token("routeAmber") : Color.token("route"))
                        Text(snapshot.recovery).font(.body.weight(.semibold))
                            .foregroundStyle(warning ? Color.token("routeWarnText") : Color.token("textPrimary"))
                        Image(systemName: "chevron.right").font(.caption2.bold()).foregroundStyle(.secondary)
                    }
                    Text(route.after).font(.callout).foregroundStyle(Color.token("textSecondary"))
                }
                .fixedSize(horizontal: false, vertical: true).frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
            }
            .buttonStyle(.plain).accessibilityIdentifier("overview.recovery")
            if ready && snapshot.primary != .resume {
                RecoveryToggle(short: true)
            } else if !model.sessionReadOnly && snapshot.primary != .resume {
                Button(SharedCopy.t(model.autoReconnect ? "workspace.routeSetup" : model.monitoringMode == .manual ?
                                    "workspace.routeOn" : "workspace.routeManage")) { open(.recovery) }
                    .fixedSize().accessibilityIdentifier("overview.configure")
            }
        }
        .padding(.horizontal, 24).padding(.vertical, 13)
        .background(Color.token("surfaceMuted")).overlay(alignment: .top) { Divider() }
    }
}

struct ConnectionOverview: View {
    @EnvironmentObject private var model: AppModel
    @Environment(\.accessibilityReduceMotion) private var reduce
    let snapshot: ConnectivityPresentation
    let open: (DashboardDestination) -> Void
    let tourInProgress: Bool
    @Binding var selected: ConnectionRoute.Stop?
    var wide = false
    @State private var hovered: ConnectionRoute.Stop?
    @ScaledMetric(relativeTo: .largeTitle) private var titleSize: CGFloat = 26
    @ScaledMetric(relativeTo: .headline) private var stationSize: CGFloat = 15

    var body: some View {
        let route = ConnectionRoute(model, snapshot)
        VStack(spacing: 0) {
            verdict(route).tourTarget(.status)
            GeometryReader { proxy in
                ScrollView {
                    VStack(alignment: .leading, spacing: 0) {
                        if let error = model.manualNetworkReadError {
                            Banner(tone: "warning", title: error).padding(.bottom, 12)
                        }
                        let unit = min(94, max(60, (proxy.size.height - CGFloat(route.readings.count) * 27 - 100) / 2.64))
                        ForEach(route.stations) { stop in
                            station(stop, route: route, height: unit)
                        }
                        if !model.networkAvailable {
                        }
                        Spacer(minLength: 9)
                        if !wide { recent }
                    }
                    .padding(.horizontal, 24).padding(.top, 11).padding(.bottom, 8)
                    .frame(minHeight: proxy.size.height, alignment: .top)
                }
            }
            RouteFooter(snapshot: snapshot, route: route, open: open)
        }
        .onChange(of: model.networkRevision) { _, _ in selected = nil }
    }

    private func verdict(_ route: ConnectionRoute) -> some View {
        let headline = Text(route.headline).font(.system(size: titleSize, weight: .semibold))
            .accessibilityIdentifier("connection.headline").accessibilityAddTraits([.isHeader, .updatesFrequently])
        let actions = ConnectionActions(snapshot: snapshot, open: open, allowReturn: !tourInProgress)
        return VStack(alignment: .leading, spacing: 4) {
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 16) { headline.fixedSize(); Spacer(minLength: 0); actions }
                VStack(alignment: .leading, spacing: 8) { headline; actions }
            }
            if !route.explanation.isEmpty {
                Text(route.explanation).font(.body).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true).accessibilityIdentifier("connection.explanation")
            }
        }.frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 24).padding(.top, 8).padding(.bottom, 14)
    }

    private func station(_ stop: ConnectionRoute.Station, route: ConnectionRoute, height: CGFloat) -> some View {
        let last = stop.id == .web
        let active = selected == stop.id
        let second = route.split && stop.id == .campus
        let warning = stop.point == .rejected || stop.point == .caution
        let minimum = last ? 0 : active && !wide ? 44 : stop.id == .device ? height * 0.67 : height
        return VStack(alignment: .leading, spacing: 0) {
            VStack(alignment: .leading, spacing: 0) {
                Button {
                    withAnimation(reduce ? nil : .easeInOut(duration: 0.16)) { selected = active ? nil : stop.id }
                } label: {
                    HStack(alignment: .top, spacing: 10) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text(stop.name).font(.system(size: stationSize, weight: .semibold)).lineLimit(2).help(stop.name)
                            if !stop.fact.isEmpty {
                                Text(stop.fact).font(.callout).foregroundStyle(Color.token(warning ?
                                    (stop.point == .rejected ? "routeRedText" : "routeWarnText") : "textSecondary"))
                                    .fixedSize(horizontal: false, vertical: true)
                            }
                        }
                        Spacer(minLength: 0)
                        if last, let stamp = snapshot.timestamp {
                            Text(stamp, style: .time).monospacedDigit().font(.callout).foregroundStyle(.secondary)
                        }
                        Image(systemName: "chevron.right").font(.caption.bold())
                            .rotationEffect(.degrees(active && !wide ? 90 : 0)).foregroundStyle(.secondary).frame(width: 12, height: 20)
                    }.frame(minHeight: 27, alignment: .top).contentShape(Rectangle())
                }.buttonStyle(.plain)
                .background(RoundedRectangle(cornerRadius: 8).fill(Color.token("route").opacity(hovered == stop.id || active && wide ? 0.08 : 0)).padding(-7))
                .onHover { hovered = $0 ? stop.id : nil }
                .accessibilityIdentifier("route." + String(stop.id.rawValue))
                .accessibilityValue(active ? SharedCopy.t("workspace.routeDismiss") : SharedCopy.t("workspace.routeDetail"))
                if active && !wide { RouteDetail(stop: stop.id, snapshot: snapshot, open: open).padding(.top, 10) }
            }
            .padding(.leading, 44).padding(.bottom, last ? 9 : 17)
            .frame(minHeight: minimum, alignment: .top)
            .background(alignment: .leading) {
                if last && stop.leg != .unknown {
                    RouteLeg(leg: stop.leg).frame(width: 22).padding(.top, 10)
                } else if !last {
                    RouteLeg(leg: stop.leg, rejected: stop.point == .rejected, branch: second).frame(width: 22)
                        .offset(x: second ? 17 : 0, y: 10)
                    if route.split && (second || stop.id == .access) {
                        if second {
                            RouteLeg(leg: .solid).frame(width: 22).offset(y: 10)
                        } else {
                            Canvas { context, size in
                                var fork = Path()
                                fork.move(to: CGPoint(x: 11, y: 10))
                                fork.addCurve(to: CGPoint(x: 28, y: 44), control1: CGPoint(x: 11, y: 26), control2: CGPoint(x: 28, y: 28))
                                fork.addLine(to: CGPoint(x: 28, y: size.height + 10))
                                context.stroke(fork, with: .color(.token("routeOther")), lineWidth: 6)
                            }.frame(width: 44)
                        }
                    }
                }
            }
            .overlay(alignment: .topLeading) { RouteDot(point: stop.point, branch: second).offset(x: second ? 17 : 0, y: -1) }
            if last {
                ForEach(route.readings) { value in
                    HStack(spacing: 0) {
                        ZStack {
                            if stop.leg == .unknown {
                                Circle().fill(Color.token("routeDots")).frame(width: 5, height: 5)
                            } else {
                                Rectangle().fill(Color.token(stop.leg == .past ? "routeOld" : "route")).frame(width: 6)
                                    .padding(.bottom, value.id == route.readings.last?.id ? 11 : 0)
                                Circle().fill(Color.token("surface")).frame(width: 4, height: 4)
                            }
                            if value.warning {
                                Image(systemName: "exclamationmark.circle.fill").foregroundStyle(Color.token("routeAmber")).font(.body)
                            }
                        }.frame(width: 22, height: 28).padding(.trailing, 22)
                        Text(value.name).lineLimit(1).truncationMode(.middle).help(value.name)
                        Spacer(minLength: 6)
                        Text(value.result).monospacedDigit().foregroundStyle(Color.token(value.warning ? "routeWarnText" : "textSecondary"))
                    }.font(.body).frame(minHeight: 27).padding(.trailing, 22).accessibilityElement(children: .combine)
                }
            }
        }
    }

    private var recent: some View {
        let samples = model.currentHealth.samples
        let bad = samples.last { !$0.online }
        return Button {
            if let bad { open(.sample(bad.id)) } else { open(.records) }
        } label: {
            HStack {
                Text(bad.map { SharedCopy.f("workspace.routeFailure", ["time": $0.date.formatted(date: .abbreviated, time: .shortened)]) } ??
                    SharedCopy.t(samples.isEmpty ? "workspace.routeSee" : "workspace.routePast"))
                Spacer()
                Image(systemName: "chevron.right").font(.caption.bold())
            }.font(.callout).foregroundStyle(Color.token("textSecondary")).frame(minHeight: 30).contentShape(Rectangle())
        }.buttonStyle(.plain).accessibilityIdentifier("route.recent")
    }
}
struct RouteDetail: View {
    @EnvironmentObject private var model: AppModel
    let stop: ConnectionRoute.Stop
    let snapshot: ConnectivityPresentation
    let open: (DashboardDestination) -> Void

    var body: some View {
        VStack(alignment: .leading, spacing: 9) {
            switch stop {
            case .device:
                Text(NetworkNaming.display(model.interfaceSummary))
                Text(SharedCopy.t("env.systemProbe") + "与" + SharedCopy.t("env.physicalProbe"))
                FlowLayout(spacing: 14) {
                    Button(SharedCopy.t("dashboard.network")) { open(.network) }
                }.foregroundStyle(.tint)
            case .access:
                if let name = snapshot.attachment { Text(name).textSelection(.enabled) }
                if let target = model.authenticationTargetName { Text(SharedCopy.f("workspace.scope", ["target": target])) }
                FlowLayout(spacing: 14) {
                    Button(SharedCopy.t("memory.title")) { open(.memories) }
                    Button(SharedCopy.t("workspace.routeAuto")) { open(.recovery) }
                }.foregroundStyle(.tint)
            case .campus:
                Text(SharedCopy.t(model.campusVerificationHintKey))
                if let message = model.memoryVerificationMessage { Text(message) }
                FlowLayout(spacing: 14) {
                    Button(SharedCopy.t("account.title")) { open(.account) }
                    Button(SharedCopy.t("workspace.routeAuto")) { open(.recovery) }
                    if model.canVerifyCurrentCampusService {
                        Button(SharedCopy.t("workspace.routeVerify")) { model.verifyCurrentCampusService() }
                            .accessibilityIdentifier("campus.verify")
                    }
                }.foregroundStyle(.tint)
                ConnectionActions(snapshot: snapshot, open: open, insideCampus: true)
            case .web:
                if let label = snapshot.probeLabel { Text(label) }
                FlowLayout(spacing: 14) {
                    Button(SharedCopy.t("workspace.routeCompare")) { open(.network) }
                    Button(SharedCopy.t("internet.targets.title")) { open(.websites) }
                }.foregroundStyle(.tint)
            }
        }.font(.callout).tint(Color.token("accent")).buttonStyle(.borderless)
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct RecoveryToggle: View {
    @EnvironmentObject private var model: AppModel
    var short = false
    var body: some View {
        let paused = model.pausedForAutomatic
        Button(SharedCopy.t(short ? (paused ? "workspace.routeResume" : "workspace.routePause") : (paused ? "action.resume" : "action.pause"))) {
            guard model.pausedForAutomatic == paused, model.hasSavedCredentials,
                  !model.sessionReadOnly, !model.isMaintaining, model.autoReconnect else { return }
            if paused { model.resumeAutomaticRecovery() } else { model.pauseAutomaticRecovery() }
        }
        .inlineAction()
        .accessibilityIdentifier("recovery.pauseResume")
    }
}
#endif
