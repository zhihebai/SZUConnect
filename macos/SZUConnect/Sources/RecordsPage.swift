import Foundation
import Observation

/// Selection is local to the visible ribbon; dates need not be unique.
struct RecordSampleSelection {
    private(set) var id: UUID?

    mutating func toggle(_ sampleID: UUID) {
        id = id == sampleID ? nil : sampleID
    }

    mutating func retain(among visibleIDs: [UUID]) {
        if let id, !visibleIDs.contains(id) { self.id = nil }
    }

    mutating func clear() { id = nil }

    func selected<Sample: Identifiable>(from samples: [Sample]) -> Sample? where Sample.ID == UUID {
        samples.first { $0.id == id }
    }
}

@Observable final class RecordsPageState {
    var query = ""
    var showingSamples = false
    var failuresOnly = false
    var sampleSelection = RecordSampleSelection()

    var statisticsExpanded = false
    var reportExpanded = false

    var isFiltering: Bool { failuresOnly || !query.isEmpty }
    func clearFilters() {
        query = ""
        failuresOnly = false
    }
}

import SwiftUI
#if os(iOS)
import UniformTypeIdentifiers

struct DiagnosticsDocument: FileDocument {
    static var readableContentTypes: [UTType] { [.json] }
    var data: Data
    init(data: Data) { self.data = data }
    init(configuration: ReadConfiguration) throws { data = configuration.file.regularFileContents ?? Data() }
    func fileWrapper(configuration: WriteConfiguration) throws -> FileWrapper { FileWrapper(regularFileWithContents: data) }
}

struct RecordsPage: View {
    @EnvironmentObject private var model: AppModel
    let state: RecordsPageState

    var body: some View {
        RecordsContent(state: state, events: model.events, samples: model.currentHealth.samples,
            sourceID: ObjectIdentifier(model),
            diagnosticData: { model.diagnosticExportData },
            diagnosticSummary: { model.diagnosticSummary })
            .equatable()
    }
}

/// Skip filtering and summary calculations when only probe progress changes.
struct RecordsContent: View, Equatable {
    @Bindable var state: RecordsPageState
    let events: [ConnectionEvent]
    let samples: [ConnectionSample]
    let sourceID: ObjectIdentifier
    let diagnosticData: () -> Data
    let diagnosticSummary: () -> String

    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.state === rhs.state && lhs.sourceID == rhs.sourceID && lhs.events == rhs.events && lhs.samples == rhs.samples
    }

    @State private var inspection: HistoryInspection?
    @State private var exporting = false
    @State private var exportDocument: DiagnosticsDocument?
    @State private var feedback: String?
    @State private var feedbackIsFailure = false

    private static let failureMarkers = ["登录未完成", "手动检测未通过", "拒绝了登录", "外网检测暂未通过", "网络路径暂不可用", "认证服务暂时连不上", "登录被拒绝", "网络连接暂不可用", "校园网登录服务暂时连不上", "登录未通过"]
    private func isFailure(_ event: ConnectionEvent) -> Bool {
        RecordMessageClassifier.isFailure(event, legacyMarkers: Self.failureMarkers)
    }

    private var shown: [ConnectionEvent] {
        // Events are stored newest first; the health samples use the opposite order.
        guard state.isFiltering else { return events }
        return events.filter { event in
            (state.query.isEmpty || event.displayMessage.localizedCaseInsensitiveContains(state.query)) && (!state.failuresOnly || isFailure(event))
        }
    }

    var body: some View {
        PageScroll {
            if !samples.isEmpty && !state.statisticsExpanded {
                SampleRibbon(samples: Array(samples.suffix(24))) { id in
                    if let sample = samples.last(where: { $0.id == id }) { inspection = .sample(sample) }
                }
            }
            filters
            VStack(alignment: .leading, spacing: 2) {
                DisclosureGroup(isExpanded: $state.statisticsExpanded) {
                    health.padding(.bottom, 10)
                } label: {
                    Text(SharedCopy.t("workspace.summary")).font(.headline)
                }.accessibilityIdentifier("records.statistics")
                Divider()
                DisclosureGroup(isExpanded: $state.reportExpanded) {
                    diagnostics.padding(.bottom, 10)
                } label: {
                    Text(SharedCopy.t("workspace.showReports")).font(.headline)
                }.accessibilityIdentifier("records.reports")
            }
            .disclosureGroupStyle(FullRowDisclosureStyle())
            if state.showingSamples { sampleList } else { list }
        }
        .sheet(item: $inspection) { HistorySheet(item: $0) }
        .fileExporter(isPresented: $exporting, document: exportDocument, contentType: .json,
                      defaultFilename: "SZUConnect-diagnostics") { result in
            defer { exportDocument = nil }
            switch result {
            case .success: feedback = SharedCopy.t("records.exportDone"); feedbackIsFailure = false
            case .failure(let error):
                let value = error as NSError
                if value.domain != NSCocoaErrorDomain || value.code != NSUserCancelledError {
                    feedback = SharedCopy.t("records.exportFailed")
                    feedbackIsFailure = true
                }
            }
        }
    }

    private var filters: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            FlowLayout(spacing: SharedTokens.spaceL) {
                Picker(SharedCopy.t("records.title"), selection: $state.showingSamples) {
                    Text(SharedCopy.t("records.activities")).tag(false)
                    Text(SharedCopy.t("records.samples")).tag(true)
                }
                .pickerStyle(.segmented).labelsHidden().fixedSize()
                .accessibilityIdentifier("records.type")
                Toggle(SharedCopy.t("records.failuresOnly"), isOn: $state.failuresOnly)
                    .accessibilityIdentifier("records.failures")
            }
            HStack(spacing: SharedTokens.spaceS) {
                TextField(SharedCopy.t("records.search"), text: $state.query)
                    .textFieldStyle(.roundedBorder)
                    .accessibilityLabel(SharedCopy.t("records.search"))
                    .accessibilityIdentifier("records.search")
                if state.isFiltering {
                    Button(SharedCopy.t("records.clearFilters")) { state.clearFilters() }
                        .fixedSize()
                        .accessibilityIdentifier("records.clearFilters")
                }
            }
            .frame(minHeight: 32)
        }
    }

    private var diagnostics: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            FlowLayout(spacing: SharedTokens.spaceM) {
                ActionButton(title: SharedCopy.t("action.copyDiagnostics"), icon: "copy", action: copySummary)
                    .help(SharedCopy.t("records.diagnostics.copyHint"))
                    .accessibilityHint(SharedCopy.t("records.diagnostics.copyHint"))
                    .accessibilityIdentifier("records.copySummary")
                ActionButton(title: SharedCopy.t("action.exportDiagnostics"), icon: "download", action: chooseReportDestination)
                    .help(SharedCopy.t("records.diagnostics.exportHint"))
                    .accessibilityHint(SharedCopy.t("records.diagnostics.exportHint"))
                    .disabled(exporting).accessibilityIdentifier("records.exportReport")
                InfoButton(topic: "recordDiagnostics")
            }
            Text(SharedCopy.t("records.exportPrivacy")).font(AppFont.caption)
                .foregroundStyle(Color.token("textSecondary")).fixedSize(horizontal: false, vertical: true)
            if let feedback {
                Text(feedback).font(AppFont.caption).foregroundStyle(Color.tone(feedbackIsFailure ? "warning" : "success"))
                    .accessibilityAddTraits(.updatesFrequently)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }

    private func copySummary() {
        // Copy the full current report, independent of the list filters.
        let summary = diagnosticSummary()
        Clipboard.copy(summary)
        feedback = SharedCopy.t("records.copyDone"); feedbackIsFailure = false
    }

    private func chooseReportDestination() {
        exportDocument = DiagnosticsDocument(data: diagnosticData())
        exporting = true
    }

    private static func stamp(_ date: Date) -> String {
        date.formatted(.dateTime.month().day().hour().minute().second())
    }

    private var health: some View {
        let recent = Array(samples.suffix(24))
        return VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            HStack(spacing: 4) {
                Text(SharedCopy.t("records.health.title")).font(AppFont.headline).accessibilityAddTraits(.isHeader)
                InfoButton(topic: "records")
                Spacer(minLength: 0)
            }
            if samples.isEmpty {
                Text(SharedCopy.t("records.range.none")).font(AppFont.body).foregroundStyle(Color.token("textSecondary"))
            } else {
                Text(Self.healthLine(samples)).font(AppFont.bodyStrong)
            }
            // Show retention, the stored time range and the 24 newest samples.
            VStack(alignment: .leading, spacing: 2) {
                Text(SharedCopy.f("records.range.retention", ["max": "360"]))
                if let first = samples.first?.date, let last = samples.last?.date {
                    Text(SharedCopy.f("records.range.stored", ["count": String(samples.count), "from": Self.stamp(first), "to": Self.stamp(last)]))
                }
                if recent.count < samples.count, let ribbonFirst = recent.first?.date, let ribbonLast = recent.last?.date {
                    Text(SharedCopy.f("records.range.ribbon", ["count": String(recent.count), "from": Self.stamp(ribbonFirst), "to": Self.stamp(ribbonLast)]))
                }
            }
            .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            if !recent.isEmpty {
                SampleRibbon(samples: recent, selected: state.sampleSelection.id) { state.sampleSelection.toggle($0) }
                Text(SharedCopy.t("records.ribbon.hint")).font(AppFont.caption).foregroundStyle(Color.token("textTertiary"))
                if let picked = state.sampleSelection.selected(from: recent) {
                    HStack {
                        Text(picked.observationLabel).font(.callout)
                        Button(SharedCopy.t("records.detail.title")) { inspection = .sample(picked) }
                        Button(SharedCopy.t("records.detail.close")) { state.sampleSelection.clear() }
                    }.controlSize(.small)
                }
            }
            let complete = samples.filter { $0.probeMode == "complete" }
            if !complete.isEmpty {
                Text(SharedCopy.f("dashboard.completeHistory", ["passed": String(complete.filter(\.allSelectedPassed).count), "total": String(complete.count)]))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            }
        }
        .onChange(of: recent.map(\.id), initial: true) { _, visibleIDs in
            state.sampleSelection.retain(among: visibleIDs)
        }
    }

    private static func healthLine(_ samples: [ConnectionSample]) -> String {
        let count = samples.count
        let online = samples.reduce(0) { $0 + ($1.online ? 1 : 0) }
        let percent = (online * 100 + count / 2) / max(count, 1)
        var line = SharedCopy.f("records.health.samples", ["count": String(count)]) + "，"
            + SharedCopy.f("records.health.successRate", ["percent": String(percent)])
        if let latency = ConnectionHealth.medianLatency(of: samples).flatMap(ConnectivityEndpointResult.displayMilliseconds) {
            line += "，" + SharedCopy.f("records.health.latency", ["ms": String(latency)])
        }
        return line
    }

    @ViewBuilder private var sampleList: some View {
        let items = samples.reversed().filter { $0.matchesSearch(state.query, failuresOnly: state.failuresOnly) }
        if items.isEmpty {
            placeholder(empty: samples.isEmpty)
        } else {
            LazyVStack(alignment: .leading, spacing: 0) {
                ForEach(items) { sample in
                    row(.sample(sample), title: sample.observationTitle, tone: sample.observationTone,
                        subtitle: NetworkNaming.human(sample.interface).title +
                            (sample.displayLatency.map { " " + String($0) + " ms" } ?? ""))
                }
            }
        }
    }

    @ViewBuilder private var list: some View {
        let items = shown
        if items.isEmpty {
            placeholder(empty: events.isEmpty)
        } else {
            LazyVStack(alignment: .leading, spacing: 0) {
                ForEach(items) { event in
                    row(.event(event), title: event.displayMessage, tone: isFailure(event) ? "warning" : "neutral")
                }
            }
        }
    }

    private func placeholder(empty: Bool) -> some View {
        VStack(alignment: .leading, spacing: 6) {
            Text(SharedCopy.t(empty ? "records.empty.title" : "records.noMatch.title")).font(.headline)
            Text(SharedCopy.t(empty ? "records.empty.detail" : "records.noMatch.detail"))
                .foregroundStyle(Color.token("textSecondary")).fixedSize(horizontal: false, vertical: true)
        }.padding(.vertical, 10)
    }

    @ViewBuilder private func row(_ item: HistoryInspection, title: String, tone: String, subtitle: String? = nil) -> some View {
        Button { inspection = item } label: {
            HStack(alignment: .firstTextBaseline, spacing: 14) {
                VStack(alignment: .leading, spacing: 3) {
                    Text(item.date.formatted(date: .omitted, time: .standard)).font(.body.monospacedDigit())
                    Text(item.date.formatted(.dateTime.month().day())).font(.caption)
                }.foregroundStyle(Color.token("textSecondary")).fixedSize()
                Image(systemName: tone == "warning" ? "exclamationmark.triangle" : tone == "success" ? "checkmark" : "circle")
                    .font(.callout).foregroundStyle(Color.tone(tone)).frame(width: 14)
                    .accessibilityHidden(true)
                VStack(alignment: .leading, spacing: 4) {
                    Text(title).font(.body).fixedSize(horizontal: false, vertical: true)
                    if let subtitle { Text(subtitle).font(.callout).foregroundStyle(Color.token("textSecondary")) }
                }
                Spacer(minLength: 0)
                Image(systemName: "chevron.right").font(.caption.bold()).foregroundStyle(.secondary)
            }
            .padding(.vertical, 10)
            .frame(maxWidth: .infinity, alignment: .leading).contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(item.date.formatted(date: .abbreviated, time: .standard) + "，" + title + (subtitle.map { "，" + $0 } ?? ""))
        .accessibilityIdentifier("records.open." + item.id.uuidString)
        Divider()
    }
}

/// Retain the selected entry even if it leaves the rolling history.
enum HistoryInspection: Identifiable {
    case event(ConnectionEvent)
    case sample(ConnectionSample)
    var id: UUID {
        switch self { case .event(let e): e.id; case .sample(let s): s.id }
    }
    var date: Date {
        switch self { case .event(let e): e.date; case .sample(let s): s.date }
    }
    var titleKey: String {
        switch self { case .event: "workspace.eventDetail"; case .sample: "records.detail.title" }
    }
}

struct HistorySheet: View {
    let item: HistoryInspection
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            SheetHeading(title: SharedCopy.t(item.titleKey), identifier: "records.closeDetail") { dismiss() }
            Divider()
            ViewThatFits(in: .vertical) {
                details.fixedSize(horizontal: false, vertical: true)
                ScrollView { details }
            }
        }
        .background(Color.token("surface"))
    }

    private var details: some View {
        VStack(alignment: .leading, spacing: 14) {
            Text(item.date.formatted(date: .long, time: .standard))
                .font(.callout.monospacedDigit()).foregroundStyle(Color.token("textSecondary"))
            switch item {
            case .event(let event): eventDetails(event)
            case .sample(let sample): sampleDetails(sample)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .fixedSize(horizontal: false, vertical: true)
        .padding(20)
    }

    @ViewBuilder private func eventDetails(_ event: ConnectionEvent) -> some View {
        Text(event.displayMessage).font(.title3.weight(.medium))
        if let context = event.context {
            Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 8) {
                common(operation: context.operation, mode: context.monitoringMode, area: context.area)
                let verification = context.campusVerification.state
                field("workspace.serviceResult", SharedCopy.t(verification == "confirmed" ? "workspace.checkedService"
                    : verification == "checking" ? "workspace.checkingService"
                    : verification == "unconfirmed" ? "workspace.unconfirmedService" : "workspace.uncheckedService"))
            }
        }
        if let auth = event.authentication {
            Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 8) {
                field("workspace.loginResponse", SharedCopy.t(authTitle(auth.result)))
                if let actual = CampusArea(rawValue: auth.area) {
                    field("workspace.usedArea", actual.title)
                }
            }
        }
        if let advice = advice(event) { guidance(advice) }
    }

    private func authTitle(_ result: String) -> String {
        switch result {
        case "success": "workspace.loginSuccess"
        case "rejected", "invalidCredentials": "workspace.loginDenied"
        case "security": "workspace.loginSecurity"
        case "cancelled": "workspace.loginAborted"
        case "challengeRefused": "workspace.loginChallenge"
        case "unavailable": "workspace.loginUnavailable"
        default: "workspace.loginUnknown"
        }
    }

    private func advice(_ event: ConnectionEvent) -> String? {
        switch event.authentication?.result ?? event.context?.status {
        case "uncertain": "workspace.wasUncertain"
        case "security": "workspace.wasUnsafe"
        case "invalidCredentials": "status.rejected.detail"
        case "cancelled": "workspace.wasCancelled"
        case "offline", "unconfirmed", "unavailable", "noNetwork": "workspace.wasFailure"
        default: nil
        }
    }

    @ViewBuilder private func sampleDetails(_ sample: ConnectionSample) -> some View {
        Text(sample.observationTitle).font(.title3.weight(.semibold)).foregroundStyle(Color.tone(sample.observationTone))
        let network = NetworkNaming.human(sample.interface)
        Grid(alignment: .leading, horizontalSpacing: 16, verticalSpacing: 8) {
            if let mode = sample.probeMode.flatMap(ConnectivityProbeMode.init(rawValue:)) {
                field("records.detail.mode", mode.title)
            }
            field("records.detail.apple", endpoint(sample.appleState, sample.appleMilliseconds))
            field("records.detail.microsoft", endpoint(sample.microsoftState, sample.microsoftMilliseconds))
            if let count = sample.websiteTotal, count > 0 {
                field("records.detail.sites", (sample.websitePassed.map(String.init) ?? SharedCopy.t("workspace.unknownValue")) + " / " + String(count))
            }
            if let latency = sample.displayLatency { field("records.detail.latency", String(latency) + " ms") }
            field("records.detail.link", network.title)
            if !network.technical.isEmpty { field("records.detail.technical", network.technical) }
            if let context = sample.context {
                common(operation: context.operation, mode: context.monitoringMode, area: context.area)
            }
        }
        if sample.observationCancelled {
            guidance("workspace.wasCancelled")
        } else if sample.diagnosis == .security {
            guidance("workspace.wasUnsafe")
        } else if sample.diagnosis == .portal {
            guidance("workspace.wasRedirect")
        } else if let count = sample.websiteTotal, let passed = sample.websitePassed, passed < count {
            guidance("records.websiteWarning")
        } else if sample.isPartialCompleteResult {
            guidance("workspace.wasPartial")
        } else if !sample.online {
            guidance("workspace.wasFailure")
        }
    }

    @ViewBuilder private func common(operation: String, mode: String, area: String) -> some View {
        field("workspace.runSource", SharedCopy.t(operation == "automatic" ? "workspace.byTimer" : "workspace.byHand"))
        if let value = MonitoringMode(rawValue: mode) { field("workspace.monitorMode", value.title) }
        if let value = CampusArea(rawValue: area) { field("account.areaTitle", value.title) }
    }

    private func field(_ key: String, _ value: String) -> some View {
        GridRow(alignment: .firstTextBaseline) {
            Text(SharedCopy.t(key)).font(.callout).foregroundStyle(Color.token("textSecondary")).fixedSize()
            Text(value).font(.body).monospacedDigit().fixedSize(horizontal: false, vertical: true)
        }.accessibilityElement(children: .combine)
    }

    private func endpoint(_ state: String, _ elapsed: Double?) -> String {
        let title = ConnectivityEndpointState(rawValue: state)?.title ?? SharedCopy.t("workspace.unknownValue")
        guard let ms = elapsed.flatMap(ConnectivityEndpointResult.displayMilliseconds) else { return title }
        return title + " " + String(ms) + " ms"
    }

    private func guidance(_ key: String) -> some View {
        Text(SharedCopy.t(key)).font(.callout).foregroundStyle(Color.token("textSecondary"))
            .fixedSize(horizontal: false, vertical: true)
    }
}
#endif
