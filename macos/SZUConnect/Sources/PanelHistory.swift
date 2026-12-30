#if os(macOS)
import SwiftUI

private struct ScrollingHeight: PreferenceKey {
    static let defaultValue: CGFloat = 0
    static func reduce(value: inout CGFloat, nextValue: () -> CGFloat) { value = max(value, nextValue()) }
}

/// 同一分钟内恢复时，省略重复的结束时间。
enum PanelHistoryEnd {
    static func text(_ gap: PanelTimeline.Gap) -> String {
        guard let recovery = gap.recovery else { return "" }
        let end = PanelTime.clock(recovery.date)
        return end == PanelTime.clock(gap.start) ? "" : SharedCopy.f("workspace.panel.until", ["time": end])
    }
}

/// Fit short panes and preserve actual clip-view movement for longer ones.
struct PanelScroll<Content: View>: View {
    var limit: CGFloat
    var fill = false
    var bookmark: DashboardScrollPosition?
    @ViewBuilder var content: () -> Content
    @State private var measured: CGFloat = 0
    @Environment(\.displayScale) private var displayScale

    // AppKit includes fractional clip insets in the scroll range. Leave one
    // backing pixel when fitting content, without growing fixed or capped panes.
    static func viewportHeight(content: CGFloat, limit: CGFloat, fill: Bool, scale: CGFloat) -> CGFloat {
        guard !fill, content > 0 else { return limit }
        return min(limit, ceil(content + 1 / max(1, scale)))
    }

    var body: some View {
        ScrollView {
            content()
                .frame(maxWidth: .infinity, alignment: .topLeading)
                .fixedSize(horizontal: false, vertical: true)
                .background {
                    if let bookmark { DashboardScrollMarker(position: bookmark).allowsHitTesting(false).accessibilityHidden(true) }
                    if !fill {
                        GeometryReader { geometry in
                            Color.clear.preference(key: ScrollingHeight.self, value: geometry.size.height)
                        }
                    }
                }
        }
        .scrollBounceBehavior(.basedOnSize)
        .frame(height: Self.viewportHeight(content: measured, limit: limit, fill: fill, scale: displayScale))
        // Ignore the provisional height until the scroll view has measured its content.
        .preference(key: PanelContentHeight.self, value: !fill && measured == 0 ? .infinity : 0)
        .onPreferenceChange(ScrollingHeight.self) { if $0 > 0 { measured = $0 } }
        .transformPreference(ScrollingHeight.self) { $0 = 0 }
    }
}

struct PanelHistory: View {
    @ObservedObject var session: PanelSession
    @ObservedObject private var report: DiagnosticReportExportCoordinator
    @Bindable private var state: HistorySelection
    private let rows: HistoryCollection
    let maxHeight: CGFloat
    let split: Bool

    init(session: PanelSession, timeline: PanelTimeline, maxHeight: CGFloat, split: Bool) {
        self.session = session
        self.state = session.history
        self.report = session.report
        self.rows = session.rows(for: timeline)
        self.maxHeight = maxHeight
        self.split = split
    }
    var body: some View {
        VStack(spacing: 0) {
            HStack(spacing: 2) {
                if state.searching {
                    PanelTextInput(text: $state.query, prompt: SharedCopy.t("workspace.panel.example"),
                                   label: SharedCopy.t("workspace.panel.search"), identifier: "history.query",
                                   revision: state.focusRevision, rounded: true)
                        .annotate(.history, session)
                    SmallSymbol(symbol: .close, title: SharedCopy.t("workspace.panel.endSearch")) { state.search(false) }
                } else {
                    PanelMenuButton(SharedCopy.t("workspace.panel.filterLabel"), .filter(state.filter.title),
                                    options: state.filterOptions)
                        .fixedSize().padding(.leading, -6)
                        .accessibilityIdentifier("history.filter")
                        .annotate(.history, session)
                    Spacer(minLength: 0)
                    if let feedback = session.feedback { Text(feedback).lineLimit(1).panelFont(11).foregroundStyle(Color.panelMuted).panelFade().id(feedback) }
                    SmallSymbol(symbol: .search, title: SharedCopy.t("workspace.panel.searchKey")) { state.search(true) }
                        .accessibilityIdentifier("history.search")
                    if report.busy {
                        SmallSymbol(symbol: .close, title: SharedCopy.t("workspace.panel.cancelExport")) { session.cancelExport() }
                    } else {
                        PanelMenuButton(SharedCopy.t("workspace.panel.export"), .icon(.share), options: [
                            PanelOption(SharedCopy.t("workspace.panel.copySummary")) { session.copySummary() },
                            PanelOption(SharedCopy.t("workspace.panel.exportReport")) { session.chooseExport() }
                        ]).fixedSize().accessibilityIdentifier("history.export")
                    }
                }
            }
            .frame(minHeight: 24).padding(.leading, 16).padding(.trailing, 10).padding(.top, 6).padding(.bottom, 2)

            // Once even the minimum row heights reach the cap, measuring the full
            // document cannot shrink the window. Search keeps the source height.
            let fixedHeight = session.listHeight != nil || split || rows.fillsViewport(maxHeight)
            HistoryList(session: session, state: state, rows: rows, maxHeight: maxHeight, fill: fixedHeight)
                .equatable()
        }
    }
}

/// Header or network status changes need not relayout the scroll view.
/// Selection, search and seek requests are observed directly in this subtree.
private struct HistoryList: View, Equatable {
    let session: PanelSession
    let state: HistorySelection
    let rows: HistoryCollection
    let maxHeight: CGFloat
    let fill: Bool

    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.session === rhs.session && lhs.state === rhs.state && lhs.maxHeight == rhs.maxHeight
            && lhs.fill == rhs.fill && lhs.rows == rhs.rows
    }

    var body: some View {
        let showingEmpty = rows.items.isEmpty
        // Keep row identities during a miss so clearing the query does not
        // remount the entire visible range. Hide rows from input and accessibility together.
        let keepList = fill && rows.isSearchMiss
        ScrollViewReader { scroll in
            PanelScroll(limit: maxHeight, fill: fill, bookmark: state.scroll) {
                LazyVStack(alignment: .leading, spacing: 0) {
                    if showingEmpty && !keepList {
                        emptyMessage
                    }
                    // Keep the visible control slots across filters. Selection, actions
                    // and deferred seeks still refer to the record's UUID.
                    ForEach(keepList ? rows.source : rows.items, id: \.slot) { item in
                        // One scroll target per entry, including its optional date.
                        VStack(alignment: .leading, spacing: 0) {
                            if let day = item.day {
                                Text(day).panelFont(11, weight: .semibold).foregroundStyle(Color.panelMuted)
                                    .padding(.top, 7).padding(.bottom, 2).padding(.leading, 10)
                            }
                            HistoryEntry(item: item, state: state, selected: state.selected == item.id).equatable()
                        }
                    }
                }
                .padding(.horizontal, 6).padding(.bottom, 8)
                .accessibilityElement(children: keepList ? .ignore : .contain)
                .accessibilityHidden(keepList)
            }
            .disabled(keepList)
            .opacity(keepList ? 0 : 1)
            .allowsHitTesting(!keepList)
            .accessibilityHidden(keepList)
            .overlay(alignment: .top) { if keepList { emptyMessage } }
            .panelSwitch(trigger: state.filter)
            .onChange(of: state.seekRevision, initial: true) { previous, revision in
                // Recreated lazy stacks initially estimate the document height.
                // Restore the bottom by identity only if it was actually in view.
                let restoring = previous == revision
                if restoring && (!state.scroll.atEnd || state.selected != rows.items.last?.id) { return }
                guard let id = state.selected else { return }
                let filter = state.filter, query = state.query
                DispatchQueue.main.async {
                    guard session.visible, state.seekRevision == revision, state.selected == id,
                          state.filter == filter, state.query == query else { return }
                    let current = session.rows(for: session.refreshedTimeline())
                    guard let target = current.items.first(where: { $0.id == id }) else { return }
                    if restoring && (!state.scroll.atEnd || current.items.last?.id != id) { return }
                    scroll.scrollTo(target.slot, anchor: restoring ? .bottom : .center)
                }
            }
            .onChange(of: state.filter) { _, _ in
                if let selected = state.selected, !rows.items.contains(where: { $0.id == selected }) {
                    state.select(nil)
                }
                if state.selected == nil { scrollToStart(scroll) }
            }
            .onChange(of: state.query) { _, _ in scrollToStart(scroll) }
        }
    }

    private var emptyMessage: some View {
        Text(rows.empty).frame(maxWidth: .infinity).padding(.vertical, 18).foregroundStyle(Color.panelMuted)
    }

    private func scrollToStart(_ scroll: ScrollViewProxy) {
        guard state.scroll.offset > 0, let first = rows.items.first else { return }
        scroll.scrollTo(first.slot, anchor: .top)
    }
}

struct HistoryCollection: Equatable {
    struct Row: Identifiable, Equatable {
        let id: UUID
        let date: Date
        fileprivate var slot = 0
        var day: String?
        let title: String
        var trailing = ""
        var sample: ConnectionSample?
        var log: [(Date?, String)] = []

        static func == (lhs: Self, rhs: Self) -> Bool {
            lhs.id == rhs.id && lhs.slot == rhs.slot && lhs.date == rhs.date && lhs.day == rhs.day && lhs.title == rhs.title
                && lhs.trailing == rhs.trailing && lhs.sample == rhs.sample && lhs.log.elementsEqual(rhs.log, by: ==)
        }
    }
    static let minimumLineHeight: CGFloat = 18
    static let rowInset: CGFloat = 3
    fileprivate let source: [Row]
    var isSearchMiss: Bool { items.isEmpty && !source.isEmpty }
    func fillsViewport(_ height: CGFloat) -> Bool {
        CGFloat(source.count) * (Self.minimumLineHeight + 2 * Self.rowInset) >= height
    }

    let items: [Row]
    let empty: String

    init(timeline: PanelTimeline, events: [ConnectionEvent], now: Date, filter: PanelFilter) {
        var values: [Row] = []
        let calendar = Calendar.current
        var lastDay: Date?
        func include(_ row: Row) {
            var entry = row
            entry.slot = values.count
            if lastDay.map({ calendar.isDate($0, inSameDayAs: entry.date) }) != true {
                lastDay = entry.date
                entry.day = PanelTime.day(entry.date, now: now)
            }
            values.append(entry)
        }
        switch filter {
        case .incidents:
            for gap in timeline.gaps.reversed() {
                var log: [(Date?, String)] = gap.story(events).map { ($0.0, $0.1) }
                if let item = gap.samples.first, !item.interface.isEmpty { log.append((nil, NetworkNaming.display(item.interface))) }
                if gap.recovery == nil { log.append((nil, SharedCopy.t("workspace.panel.noRecovery"))) }
                include(.init(id: gap.id, date: gap.start, title: gap.title,
                    trailing: PanelHistoryEnd.text(gap), log: log))
            }
        case .samples:
            for p in timeline.points.reversed() {
                let s = p.sample
                var detail = s.panelDetails
                if let context = s.context {
                    detail += "，" + (context.operation == "automatic" ? SharedCopy.t("workspace.byTimer") : SharedCopy.t("workspace.byHand"))
                    if let entry = CampusArea(rawValue: context.area) { detail += "，" + entry.title }
                }
                include(.init(id: s.id, date: s.date, title: s.panelTitle, sample: s,
                              log: [(nil, detail), (nil, "Apple " + s.appleValue + "，Microsoft " + s.microsoftValue)]))
            }
        case .events:
            for e in events {
                var log: [(Date?, String)] = [(e.date, e.displayMessage)]
                if let c = e.context {
                    let method = c.operation == "automatic" ? SharedCopy.t("workspace.byTimer") : SharedCopy.t("workspace.byHand")
                    let area = CampusArea(rawValue: c.area)?.title ?? ""
                    let mode = MonitoringMode(rawValue: c.monitoringMode)?.title ?? ""
                    log.append((nil, [method, mode, area].filter { !$0.isEmpty }.joined(separator: "，")))
                    let key = c.campusVerification.state
                    let result = key == "confirmed" ? "workspace.checkedService" : key == "checking" ? "workspace.checkingService"
                        : key == "unconfirmed" ? "workspace.unconfirmedService" : "workspace.uncheckedService"
                    log.append((nil, SharedCopy.t(result)))
                }
                if let auth = e.authentication {
                    let area = CampusArea(rawValue: auth.area)?.title ?? ""
                    log.append((nil, area + "　" + Self.loginResult(auth.result)))
                }
                let advice: String? = switch e.authentication?.result ?? e.context?.status {
                case "uncertain": "workspace.wasUncertain"
                case "security": "workspace.wasUnsafe"
                case "invalidCredentials", "rejected": "status.rejected.detail"
                case "cancelled": "workspace.wasCancelled"
                case "offline", "unconfirmed", "unavailable", "noNetwork": "workspace.wasFailure"
                default: nil
                }
                if let advice { log.append((nil, SharedCopy.t(advice))) }
                include(.init(id: e.id, date: e.date, title: e.displayMessage, log: log))
            }
        }
        items = values
        source = values
        empty = filter == .incidents && !timeline.points.isEmpty ? SharedCopy.t("workspace.panel.noIncidents") : SharedCopy.t("workspace.panel.emptyHistory")
    }

    private init(items: [Row], empty: String, source: [Row]) {
        self.source = source
        self.items = items
        self.empty = empty
    }

    /// Transfer each heading to the first match, even if the original first row was hidden.
    func matching(_ word: String) -> Self {
        guard !word.isEmpty else { return self }
        var matches: [Row] = []
        var day = ""
        var heading: String?
        for row in items {
            if let label = row.day { day = label; heading = label }
            let key = [day, PanelTime.clock(row.date, seconds: true), row.title, row.trailing]
                + row.log.map { item in (item.0.map { PanelTime.clock($0, seconds: true) } ?? "") + " " + item.1 }
            guard key.joined(separator: " ").localizedCaseInsensitiveContains(word)
                || row.sample?.matchesSearch(word, failuresOnly: false) == true else { continue }
            var entry = row
            entry.day = heading
            heading = nil
            matches.append(entry)
        }
        if !matches.isEmpty && matches.count == items.count { return self }
        return Self(items: matches, empty: SharedCopy.t("workspace.panel.noMatch"), source: source)
    }

    static func loginResult(_ result: String) -> String {
        let key = switch result {
        case "success": "workspace.loginSuccess"
        case "rejected", "invalidCredentials": "workspace.loginDenied"
        case "security": "workspace.loginSecurity"
        case "cancelled": "workspace.loginAborted"
        case "challengeRefused": "workspace.loginChallenge"
        case "unavailable": "workspace.loginUnavailable"
        default: "workspace.loginUnknown"
        }
        return SharedCopy.t(key)
    }
}

private struct HistoryEntry: View, Equatable {
    let item: HistoryCollection.Row
    let state: HistorySelection
    let selected: Bool

    static func == (lhs: Self, rhs: Self) -> Bool {
        lhs.state === rhs.state && lhs.selected == rhs.selected && lhs.item == rhs.item
    }

    @State private var hover = false
    private var palette = PanelPalette()

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Button { state.select(state.selected == item.id ? nil : item.id) } label: {
                HStack(alignment: .firstTextBaseline, spacing: item.sample == nil ? 10 : 8) {
                    Text(PanelTime.clock(item.date, seconds: item.sample != nil))
                        .monospacedDigit().foregroundStyle(selected ? Color.white.opacity(0.86) : .panelMuted)
                        .fixedSize().frame(minWidth: item.sample == nil ? 38 : 52, alignment: .leading)
                    Text(item.title).frame(maxWidth: .infinity, alignment: .leading)
                    if let sample = item.sample {
                        HStack(spacing: 8) {
                            let apple = sample.appleValue, microsoft = sample.microsoftValue
                            Text(apple).frame(minWidth: 46, alignment: .trailing).accessibilityLabel("Apple " + apple)
                            Text(microsoft).frame(minWidth: 50, alignment: .trailing).accessibilityLabel("Microsoft " + microsoft)
                        }.monospacedDigit().panelFont(11).foregroundStyle(selected ? Color.white.opacity(0.86) : .panelMuted).layoutPriority(-1)
                    } else if !item.trailing.isEmpty { Text(item.trailing).fixedSize().monospacedDigit() }
                }
                .panelFont().frame(minHeight: HistoryCollection.minimumLineHeight)
                .padding(.vertical, HistoryCollection.rowInset).padding(.horizontal, 10)
                .foregroundStyle(selected ? Color.white : Color.panelInk)
                .background(selected ? palette.accent : hover ? Color.panelFill : .clear, in: RoundedRectangle(cornerRadius: 5))
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .onHover { hover = $0 }
            .accessibilityValue(selected ? SharedCopy.t("disclosure.expanded") : SharedCopy.t("disclosure.collapsed"))
            .accessibilityIdentifier("history.row")
            if selected {
                VStack(alignment: .leading, spacing: 3) {
                    ForEach(item.log.indices, id: \.self) { index in
                        let line = item.log[index]
                        HStack(alignment: .firstTextBaseline, spacing: 8) {
                            Text(line.0.map { PanelTime.clock($0, seconds: true) } ?? "")
                                .monospacedDigit().foregroundStyle(Color.panelMuted).fixedSize().frame(minWidth: 48, alignment: .leading)
                            Text(line.1).fixedSize(horizontal: false, vertical: true).panelSelection(for: line.1)
                        }
                    }
                }
                .panelFont(11)
                .padding(.horizontal, 10).padding(.top, 5).padding(.bottom, 10)
                .panelFade()
            }
        }
    }
}
#endif
