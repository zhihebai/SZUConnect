#if os(iOS)
import SwiftUI

enum AppSheet: String, Identifiable {
    case help, about
    var id: String { rawValue }
}
enum DashboardDestination: Equatable {
    case account, recovery, network, websites, wifiRecovery, memories, settings
    case tutorial, quickStart, help, about
    case records, sample(UUID), home, back
}
/// Navigation and drafts survive page changes. Password visibility stays local to the editor.
@MainActor
final class DashboardSession: ObservableObject {
    @Published var navigation = DashboardNavigation()
    @Published var tour: TourProgress?
    private var beforeTour: DashboardNavigation?
    func visit(_ destination: AppPage) {
        guard destination != navigation.page else { return }
        navigation.visit(destination)
    }
    func back() { navigation.back() }
    func beginTutorial() {
        if tour == nil { beforeTour = navigation }
        tour = TourProgress()
        navigation.showStep("status")
    }
    func leaveTutorial() {
        tour = nil
        if let beforeTour { navigation = beforeTour }
        beforeTour = nil
    }
    let connection = ConnectionPageState()
    let records = RecordsPageState()
    let help = HelpDisclosureState()
}

struct ContentView: View {
    @EnvironmentObject private var model: AppModel
    @AppStorage("appearanceMode") private var appearance = AppearancePreference.system.rawValue
    @State private var previewAppearance = AppearancePreference.system.rawValue
    @StateObject private var session = DashboardSession()
    private var page: AppPage { session.navigation.page }
    @State private var sheet: AppSheet?
    @State private var inspection: HistoryInspection?
    @State private var showWhatsNew = false
    private var tour: TourProgress? {
        get { session.tour }
        nonmutating set { session.tour = newValue }
    }

    var body: some View {
        VStack(spacing: 0) {
            dashboardToolbar.padding(.horizontal, 12).background(.bar)
            Divider()
            if let progress = tour {
                OnboardingView(progress: progress, back: { advanceTour(-1) }, next: { advanceTour(1) },
                               refocus: focusTour, close: { finishTour(.skipped) })
            }
            if model.isPreview {
                Text("离线预览，不联网、不读取账号")
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .frame(maxWidth: .infinity, alignment: .leading).padding(.horizontal, 24).padding(.top, 8)
            }
            if showWhatsNew {
                HStack(spacing: 12) {
                    Text(SharedCopy.t("dashboard.whatsNew")).font(AppFont.caption)
                    Spacer()
                    Button(SharedCopy.t("action.rewatchTutorial")) {
                        guard !model.isMaintaining else { return }
                        showWhatsNew = false; TutorialState.dismissWhatsNew(.standard); route(.tutorial)
                    }
                    Button(SharedCopy.t("tutorial.whatsNew.dismiss")) {
                        guard !model.isMaintaining else { return }
                        showWhatsNew = false; TutorialState.dismissWhatsNew(.standard)
                    }
                }.padding(.horizontal, 24).padding(.vertical, 10).background(Color.token("accentSurface"))
            }
            VStack(spacing: 0) {
                switch page {
                case .connection:
                    GeometryReader { geo in
                        let wide = geo.size.width >= 760 && tour == nil
                        HStack(spacing: 0) {
                            ConnectionPage(open: route, page: .connection, state: session.connection,
                                           tourInProgress: tour != nil, wide: wide)
                                .frame(width: wide ? 372 : geo.size.width)
                            if wide {
                                Divider()
                                inspector
                            }
                        }
                    }.disabled(model.isMaintaining)
                case .account, .recovery, .network, .websites:
                    ConnectionPage(open: route, page: page, state: session.connection, tourInProgress: tour != nil)
                        .disabled(model.isMaintaining)
                case .records:
                    RecordsPage(state: session.records).disabled(model.isMaintaining)
                case .settings, .memories, .wifiRecovery:
                    SettingsPage(page: page, open: route, appearance: appearanceSelection)
                }
            }
            .id(page)
            .overlayPreferenceValue(TourAnchorPreference.self) { anchors in
                if let tour {
                    TourSpotlight(target: tour.step.target.flatMap { anchors[$0] })
                }
            }
        }
        .foregroundStyle(Color.token("textPrimary"))
        .background(Color.token("surface"))
        .sheet(item: $inspection) { HistorySheet(item: $0) }
        .sheet(item: $sheet) { item in
            SheetHost(sheet: item, helpDisclosure: session.help, close: { sheet = nil })
                .environmentObject(model)
                .appAppearance(AppearancePreference(rawValue: appearanceSelection.wrappedValue) ?? .system)
        }
        .appAppearance(AppearancePreference(rawValue: appearanceSelection.wrappedValue) ?? .system)
        .tint(Color.token("accent"))
        .alert(SharedCopy.t("app.name"), isPresented: Binding(get: { model.errorMessage != nil }, set: { if !$0 { model.errorMessage = nil } })) {
            Button(SharedCopy.t("action.close"), role: .cancel) { model.errorMessage = nil }
        } message: { Text(model.errorMessage ?? "") }
        .task {
            if model.sessionReadOnly { previewAppearance = appearance }
            guard tour == nil else { return }
            if canSaveTourState && TutorialState.shouldPresentAutomatically(defaults: .standard, legacy: model.legacyUserAtLaunch) { startTour() }
            showWhatsNew = !model.isPreview && !model.sessionReadOnly && TutorialState.shouldShowWhatsNew(defaults: .standard, legacy: model.legacyUserAtLaunch)
        }
        .background {
            HStack {
                Button("") { select(.connection) }.keyboardShortcut("1", modifiers: .command)
                Button("") { select(.records) }.keyboardShortcut("2", modifiers: .command)
                Button("") { select(.settings) }.keyboardShortcut("3", modifiers: .command)
                Button("") { if session.navigation.previous != nil { route(.back) } }
                    .keyboardShortcut("[", modifiers: .command)
                Button("") { select(.settings) }.keyboardShortcut(",", modifiers: .command)
                Button("") { route(.help) }.keyboardShortcut("?", modifiers: .command)
                Button("") { model.checkConnection() }.keyboardShortcut("r", modifiers: .command)
            }.frame(width: 0, height: 0).opacity(0).allowsHitTesting(false).accessibilityHidden(true)
        }
    }

    private var inspector: some View {
        VStack(alignment: .leading, spacing: 0) {
            if let stop = session.connection.routeStop.flatMap(ConnectionRoute.Stop.init(rawValue:)) {
                CurrentConnection { snapshot in
                    let item = ConnectionRoute(model, snapshot).stations[stop.rawValue]
                    PageScroll {
                        Button { session.connection.routeStop = nil } label: {
                            Label(SharedCopy.t("nav.records"), systemImage: "chevron.left")
                        }.buttonStyle(.plain)
                        Text(item.name).font(.title2.bold()).textSelection(.enabled)
                        if !item.fact.isEmpty { Text(item.fact).foregroundStyle(.secondary) }
                        RouteDetail(stop: stop, snapshot: snapshot, open: route)
                    }
                }
            } else {
                Text(SharedCopy.t("nav.records")).font(.headline).padding(.horizontal, 20).padding(.top, 14)
                RecordsPage(state: session.records)
            }
        }
    }

    private var dashboardToolbar: some View {
        HStack(spacing: 6) {
            if let previous = session.navigation.previous {
                tool("chevron.left", title: SharedCopy.f("workspace.back", ["page": SharedCopy.t(previous.titleKey)]),
                     id: "back") { route(.back) }
            }
            Text(SharedCopy.t(page.titleKey)).font(.headline)
                .fixedSize().accessibilityAddTraits(.isHeader)
            Spacer(minLength: 4)
            if page != .connection {
                tool("house", title: SharedCopy.t("workspace.home"), id: "connection") { select(.connection) }
            }
            if page != .records {
                tool("clock.arrow.circlepath", title: SharedCopy.t("nav.records"), id: "records", showsTitle: page == .connection) {
                    select(.records)
                }
            }
            if page != .settings {
                tool("gearshape", title: SharedCopy.t("nav.settings"), id: "settings", showsTitle: page == .connection) {
                    select(.settings)
                }
            }
            tool("questionmark.circle", title: SharedCopy.t("action.help"), id: "help") { route(.help) }
        }
        .frame(minHeight: 44)
        .foregroundStyle(.primary)
    }

    private func tool(_ symbol: String, title: String, id: String, showsTitle: Bool = false,
                      action: @escaping () -> Void) -> some View {
        Button(action: action) {
            HStack(spacing: 5) {
                Image(systemName: symbol).font(.system(size: 15, weight: .medium))
                if showsTitle { Text(title).font(.body) }
            }
            .fixedSize().padding(.horizontal, showsTitle ? 7 : 0)
            .frame(minWidth: 30, minHeight: 30).contentShape(Rectangle())
        }
        .buttonStyle(.plain).help(title)
        .accessibilityLabel(title)
        .accessibilityIdentifier("navigation." + id)
    }

    private func select(_ item: AppPage) {
        guard !model.isMaintaining else { return }
        session.visit(item)
    }

    private func route(_ target: DashboardDestination) {
        guard !model.isMaintaining || target == .about else { return }
        switch target {
        case .account: select(.account)
        case .websites: select(.websites)
        case .network:
            if model.physicalIdentificationNeeded { session.connection.environmentExpanded = true }
            select(.network)
        case .recovery: select(.recovery)
        case .memories: select(.memories)
        case .records: select(.records)
        case .sample(let id):
            if let sample = model.currentHealth.samples.first(where: { $0.id == id }) {
                inspection = .sample(sample)
            }
        case .settings: select(.settings)
        case .home: select(.connection)
        case .back: session.back()
        case .tutorial: startTour()
        case .wifiRecovery: select(.wifiRecovery)
        case .quickStart:
            session.help.firstUseExpanded = true
            sheet = .help
        case .help: sheet = .help
        case .about: sheet = .about
        }
    }

    private var appearanceSelection: Binding<String> {
        Binding(get: { model.isPreview || model.sessionReadOnly ? previewAppearance : appearance }, set: { value in
            guard !model.isMaintaining else { return }
            if model.isPreview || model.sessionReadOnly { previewAppearance = value }
            else { appearance = value }
        })
    }
    private var canSaveTourState: Bool { !model.isMaintaining && !model.isPreview && !model.sessionReadOnly }
    private func startTour() {
        guard !model.isMaintaining else { return }
        sheet = nil
        showWhatsNew = false
        session.beginTutorial()
        focusTour()
    }
    private func advanceTour(_ direction: Int) {
        guard var progress = tour else { return }
        if direction > 0 && progress.isLast { finishTour(.completed); return }
        progress.move(by: direction)
        tour = progress
        focusTour()
    }
    private func focusTour() {
        guard let step = tour?.step else { return }
        session.navigation.showStep(step.section)
    }
    private func finishTour(_ status: TutorialState.Status) {
        if canSaveTourState {
            if status == .completed || TutorialState.status(.standard) == .none {
                TutorialState.setStatus(status, .standard)
            }
            TutorialState.dismissWhatsNew(.standard)
        }
        session.leaveTutorial()
    }
}

struct SheetHost: View {
    let sheet: AppSheet
    @ObservedObject var helpDisclosure: HelpDisclosureState
    let close: () -> Void
    var body: some View {
        NavigationStack {
            sheetContent
                .navigationTitle(title)
                .toolbar {
                    ToolbarItem(placement: .cancellationAction) {
                        Button(SharedCopy.t("action.close"), action: close).keyboardShortcut(.cancelAction)
                    }
                }
        }
    }

    private var title: String { SharedCopy.t(sheet == .help ? "help.title" : "about.title") }

    @ViewBuilder private var sheetContent: some View {
        switch sheet {
        case .help: HelpSheet(disclosure: helpDisclosure)
        case .about: AboutSheet()
        }
    }
}
#endif
