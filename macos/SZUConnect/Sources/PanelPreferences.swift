#if os(macOS)
import AppKit
import SwiftUI

struct PanelUtilityView: View {
    @ObservedObject var session: PanelSession
    let utility: PanelUtility
    var onSize: (CGFloat, CGFloat) -> Void
    var body: some View {
        GeometryReader { box in
            let width = utility.initialSize.width
            Group {
                switch utility {
                case .preferences: PreferencesForm(session: session)
                case .help: PanelHelp(session: session)
                case .about: PanelAbout(session: session)
                }
            }
            .frame(width: width)
            .fixedSize(horizontal: false, vertical: true)
            .reportPanelHeight()
            .onPreferenceChange(PanelContentHeight.self) {
                if $0.isFinite, $0 > 0 { onSize(width, ceil($0)) }
            }
            .frame(width: box.size.width, alignment: .top)
        }
        .background(Color.token("panelSolid")).foregroundStyle(Color.panelInk)
        .ignoresSafeArea()
        .appAppearance(session.appearance)
        .panelFont(13)
    }
}

private struct PreferencesForm: View {
    @ObservedObject var session: PanelSession
    @State private var hovering: PreferencePane?
    @State private var uninstall = false
    @State private var editingAccount = false
    @State private var pointerSelection: PreferencePane?
    @FocusState private var focused: PreferencePane?
    var palette = PanelPalette()

    private func select(_ tab: PreferencePane, byPointer: Bool = false) {
        // Tab can move focus independently of the currently selected pane.
        pointerSelection = byPointer ? tab : nil
        focused = tab
        guard session.preferences.tab != tab else { return }
        session.draft.hidePassword()
        session.preferences.tab = tab
        session.walkthrough.follow(tab.guideStop)
    }

    var body: some View {
        @Bindable var state = session.preferences
        VStack(spacing: 0) {
            Text(state.tab.title).panelFont(13, weight: .semibold)
                .contentTransition(.identity)
                .accessibilityIdentifier("preferences.title")
                .frame(minHeight: 18).padding(.top, 11).accessibilityAddTraits(.isHeader)
            HStack(spacing: 2) {
                ForEach(PreferencePane.allCases, id: \.self) { tab in
                    let selected = state.tab == tab
                    Button {
                        let event = NSApp.currentEvent?.type
                        select(tab, byPointer: event == .leftMouseDown || event == .leftMouseUp)
                    } label: {
                        VStack(spacing: 2) {
                            PanelIcon(tab.symbol, size: 20)
                            Text(tab.title).panelFont(11).frame(minHeight: 15.4)
                        }
                        .padding(.top, 5).padding(.bottom, 4).frame(minWidth: 64, minHeight: 46)
                        .contentShape(Rectangle())
                        .foregroundStyle(selected ? palette.accentText : Color.panelMuted)
                        .background(selected ? Color.panelStrong : (hovering == tab ? Color.panelFill : .clear),
                                    in: RoundedRectangle(cornerRadius: 7))
                    }
                    .buttonStyle(.plain)
                    .onHover { inside in
                        if inside { hovering = tab }
                        else if hovering == tab { hovering = nil }
                    }
                    .contentShape(.focusEffect, RoundedRectangle(cornerRadius: 7))
                    .focusable()
                    .focusEffectDisabled(pointerSelection == tab)
                    .focused($focused, equals: tab)
                    .onKeyPress(keys: [.leftArrow, .rightArrow]) { press in
                        let tabs = PreferencePane.allCases
                        guard let i = tabs.firstIndex(of: tab) else { return .ignored }
                        let next = tabs[(i + tabs.count + (press.key == .rightArrow ? 1 : -1)) % tabs.count]
                        select(next)
                        return .handled
                    }
                    .accessibilityLabel(tab.title)
                    .accessibilityIdentifier("preferences." + tab.rawValue)
                    .accessibilityAddTraits(selected ? .isSelected : [])
                }
            }
            .onChange(of: focused) { _, tab in
                if tab != pointerSelection { pointerSelection = nil }
            }
            .padding(.top, 5).padding(.bottom, 7)
            Color.panelHair.frame(height: 0.5)
            // Reuse the clip view, not its editors. A new scroll view would
            // measure and mount each native list twice during a tab switch.
            ScrollViewReader { reader in
                PanelScroll(limit: 510, bookmark: state.bookmark) {
                    VStack(alignment: .leading, spacing: 9) {
                        if session.model.sessionReadOnly {
                            PreferenceRow(SharedCopy.t("workspace.panel.readOnly")) { Hint(SharedCopy.t("workspace.panel.preview")) }
                        }
                        switch state.tab {
                        case .account: LoginForm(session, editing: $editingAccount)
                        case .probe: ProbeForm(session)
                        case .general: GeneralForm(session: session, uninstall: $uninstall)
                        }
                        if let feedback = session.feedback {
                            PreferenceRow("") { Hint(feedback).panelFade().id(feedback) }
                        }
                    }
                    .padding(.leading, 20).padding(.trailing, 40)
                    .padding(.top, 18).padding(.bottom, 22)
                    .toggleStyle(PanelToggle())
                    .buttonStyle(PanelButtonStyle())
                    .id(state.tab)
                }
                .onChange(of: state.tab) { _, tab in
                    // The scroll marker restores nonzero offsets. Clear the
                    // previous pane's scroll position for a fresh page.
                    if state.bookmark.offset == 0 { reader.scrollTo(tab, anchor: .top) }
                }
            }
            .panelSwitch(trigger: state.tab)
        }
        .onChange(of: state.tab) { _, tab in
            session.draft.hidePassword()
            if session.walkthrough.active && focused != nil {
                pointerSelection = tab
                focused = tab
            }
        }
        .sheet(isPresented: $state.direct) {
            ProxyAssistantView(readOnly: session.model.userInterfaceDefaults == nil)
                .environmentObject(session.model)
                .appAppearance(session.appearance)
        }
        .sheet(isPresented: $uninstall) {
            AppUninstallSheet(model: session.model) { uninstall = false }.appAppearance(session.appearance)
        }
    }
}

private struct PreferenceRow<Content: View>: View {
    let label: String
    let content: Content
    @ScaledMetric(relativeTo: .body) private var scale: CGFloat = 1
    init(_ label: String, @ViewBuilder content: () -> Content) {
        self.label = label
        self.content = content()
    }
    var body: some View {
        HStack(alignment: .top, spacing: 10) {
            Text(label.isEmpty ? "" : label + "：")
                .multilineTextAlignment(.trailing)
                .fixedSize(horizontal: false, vertical: true)
                .padding(.top, 2).padding(.trailing, 6)
                .frame(width: min(142, 118 * scale), alignment: .trailing)
            VStack(alignment: .leading, spacing: 6) { content }
                .frame(maxWidth: .infinity, alignment: .leading)
        }
    }
}

private struct Hint: View {
    let string: String
    init(_ string: String) { self.string = string }
    var body: some View {
        Text(string).panelFont(11).foregroundStyle(Color.panelMuted).fixedSize(horizontal: false, vertical: true)
    }
}

private struct LoginForm: View {
    @ObservedObject var session: PanelSession
    @ObservedObject private var model: AppModel
    @ObservedObject private var wifi: WiFiRecoveryController
    @FocusState private var userFocus: Bool
    @Binding private var editing: Bool
    @State private var explaining = false

    init(_ session: PanelSession, editing: Binding<Bool>) {
        self.session = session
        _editing = editing
        model = session.model
        wifi = session.model.wifiRecovery
    }

    private func beginEditing() {
        editing = true
        DispatchQueue.main.async {
            guard session.preferences.tab == .account, editing else { return }
            userFocus = true
        }
    }

    var body: some View {
        @Bindable var draft = session.draft
        let open = editing || !model.hasSavedCredentials || draft.dirty(model) || draft.failure != nil
        PreferenceRow(SharedCopy.t("account.accountLabel")) {
            if !open {
                HStack(spacing: 7) {
                    Text(draft.account).textSelection(.enabled)
                    Button(SharedCopy.t("workspace.panel.change")) {
                        beginEditing()
                    }
                    .disabled(!model.permitsLocalUIChanges).accessibilityIdentifier("settings.changeAccount")
                }
                Hint(SharedCopy.t("workspace.panel.inKeychain"))
            } else {
                let placeholder = SharedCopy.t("workspace.panel.credentials")
                TextField(placeholder, text: $draft.account, prompt: Text(placeholder).foregroundColor(.panelFaint))
                    .accessibilityIdentifier("settings.account").focused($userFocus)
                    .textFieldStyle(PanelTextFieldStyle()).disabled(!model.permitsLocalUIChanges)
            }
        }
        .annotate(.account, session)
        // 账号行折叠时，输入框尚未挂载。
        .onChange(of: session.preferences.focusAccount) { _, _ in
            beginEditing()
        }
        if open {
            PreferenceRow(SharedCopy.t("account.passwordLabel")) {
                PasswordEntry(draft: draft).disabled(!model.permitsLocalUIChanges)
                if let error = draft.failure { Hint(error) }
                if draft.dirty(model) {
                    HStack(spacing: 7) {
                        Button(SharedCopy.t("action.save")) {
                            if draft.save(model) {
                                editing = false
                                session.say(SharedCopy.t("workspace.panel.saved"))
                            }
                        }
                        .buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
                        .disabled(!draft.complete || !session.mayEdit)
                        .accessibilityIdentifier("settings.save")
                        Button(SharedCopy.t("action.cancel")) {
                            draft.load(model)
                            editing = false
                        }
                        .accessibilityIdentifier("settings.revert")
                        if model.busy { Hint(SharedCopy.t("workspace.panel.saveLater")) }
                    }
                    .panelFade()
                } else if model.hasSavedCredentials {
                    Button(SharedCopy.t("action.cancel")) { editing = false }.accessibilityIdentifier("settings.stopEditing")
                } else {
                    Hint(SharedCopy.t("workspace.panel.willSave"))
                }
            }
        }
        PreferenceRow(SharedCopy.t("workspace.panel.areaLabel")) {
            AreaChoice(selection: $draft.area).disabled(!model.permitsLocalUIChanges)
            if draft.area == .dormitory { Hint(SharedCopy.t("workspace.panel.unencrypted")) }
        }
        PreferenceRow(SharedCopy.t("workspace.panel.disconnected")) {
            HStack(spacing: 6) {
                Toggle(SharedCopy.t("workspace.panel.automatic"), isOn: Binding(get: { session.enabled }, set: { session.setAutomatic($0, fromPreferences: true) }))
                    .accessibilityIdentifier("settings.automatic")
                Button { explaining.toggle() } label: {
                    Image(systemName: "info.circle").foregroundStyle(Color.panelMuted).frame(width: 18, height: 18)
                }
                .buttonStyle(FlatControl())
                .accessibilityLabel(SharedCopy.t("workspace.panel.explain"))
                .popover(isPresented: $explaining, arrowEdge: .bottom) { DisconnectExplanation().onExitCommand { explaining = false } }
            }
            Toggle(SharedCopy.t("workspace.panel.autoJoin"), isOn: Binding(get: { wifi.autoJoinEnabled }, set: wifi.setAutoJoinEnabled))
                .disabled(!wifi.autoJoinEnabled && wifi.allowedNetworks.isEmpty)
                .accessibilityIdentifier("settings.find")
            Toggle(SharedCopy.t("workspace.panel.powerOn"), isOn: Binding(get: { wifi.powerOnWhenDisconnected }, set: wifi.setPowerOnWhenDisconnected))
                .disabled(!session.canEditWiFiPower).padding(.leading, 20)
            if let error = wifi.errorMessage {
                Hint(error)
            } else if wifi.allowedNetworks.isEmpty {
                Hint(SharedCopy.t("workspace.panel.requireOpen"))
            } else if wifi.autoJoinEnabled {
                if wifi.setupIssue == .noSelection {
                    Hint(SharedCopy.t("wifiRecovery.status.noSelection"))
                } else if wifi.setupIssue == .permissionRequired {
                    Hint(SharedCopy.t("wifiRecovery.status.permissionRequired"))
                } else if !session.enabled {
                    Hint(SharedCopy.t("workspace.panel.findNeedsAuto"))
                } else if wifi.hasExistingConnection && model.usingWiredCampusRoute {
                    Hint(SharedCopy.t("workspace.panel.wiredSearch"))
                } else if ![.connected, .disabled, .joined].contains(wifi.status) {
                    Hint(wifi.displayStatus)
                }
            }
            if (model.hasUnnamedRememberedNetworks || (wifi.autoJoinEnabled && wifi.setupIssue == .permissionRequired)) && wifi.permissionStatus != .authorized {
                Button(wifi.permissionStatus == .denied ? SharedCopy.t("workspace.panel.locationSettings") : SharedCopy.t("workspace.panel.requestLocation")) { session.requestPermission() }
                    .disabled(model.userInterfaceDefaults == nil)
            }
        }
        .disabled(!model.permitsLocalUIChanges)
        .padding(.top, 12)
        PreferenceRow(SharedCopy.t("workspace.panel.trusted")) {
            NetworkList(session)
                .annotate(.wifi, session)
            if let error = model.networkNameError { Hint(error) }
            if model.memoryUnreadable { Hint(SharedCopy.t("memory.unreadable")) }
            else if model.networkDecisionPending { Hint(SharedCopy.t("workspace.panel.checkingService")) }
            else if model.memoryWriteFailed || (model.campusVerificationDisplayState == "unconfirmed" && !model.networkRemembered) {
                if let feedback = model.memoryVerificationMessage { Hint(feedback) }
            } else if model.sessionOnlyTrust && model.currentNetworkAuthorized {
                Hint(SharedCopy.t("memory.sessionTrusted"))
            }
            if !model.rememberedNetworkSameNameNoticeIDs.isEmpty { Hint(SharedCopy.t("workspace.panel.duplicateName")) }
        }
        .padding(.top, 12)
    }
}

private struct DisconnectExplanation: View {
    private let rows = [("workspace.panel.automatic", "workspace.panel.explainAuto"), ("workspace.panel.explainFindTitle", "workspace.panel.explainFind"),
                        ("workspace.panel.powerOn", "workspace.panel.explainPower"), ("workspace.panel.trusted", "workspace.panel.explainTrusted")]
    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 7) {
            ForEach(rows, id: \.0) { row in
                GridRow(alignment: .firstTextBaseline) {
                    Text(SharedCopy.t(row.0)).panelFont(12, weight: .semibold).fixedSize()
                    Text(SharedCopy.t(row.1)).panelFont(12).foregroundStyle(Color.panelMuted).fixedSize(horizontal: false, vertical: true)
                }
            }
        }
        .frame(width: 290, alignment: .leading).padding(14)
    }
}

private struct ChoiceBox<Rows: View, Tools: View>: View {
    let rows: Rows
    let tools: Tools
    init(@ViewBuilder rows: () -> Rows, @ViewBuilder tools: () -> Tools) {
        self.rows = rows()
        self.tools = tools()
    }
    var body: some View {
        VStack(spacing: 0) {
            rows
            Color.panelHair.frame(height: 0.5)
            HStack(spacing: 1) { tools }
                .frame(maxWidth: .infinity, minHeight: 20, alignment: .leading)
                .background(Color.panelFill)
        }
        .clipShape(RoundedRectangle(cornerRadius: 6))
        .panelField(radius: 6)
    }
}

// LoginForm observes all three publishers. Keep list identity independent of
// status-only updates while still passing the live model to every action.
private struct NetworkList: View {
    private let session: PanelSession
    private let records: [MemoryRecord]
    private let labels: NetworkLabels
    // rememberedNetworkDetail includes the current connection in its tooltip.
    private let currentID: String?
    private let selectedIDs: Set<String>
    private let autoJoin: Bool
    private let allowedIDs: Set<String>
    private let canEdit: Bool
    private let unavailable: Bool
    private let addAction: LinkAction?
    private let canAdd: Bool
    private let revision: UInt
    private var model: AppModel { session.model }
    private var wifi: WiFiRecoveryController { model.wifiRecovery }
    @Bindable var state: PanelPreferences
    @FocusState private var editing: Bool
    @State private var focusNewName = false
    @ScaledMetric private var rowHeight: CGFloat = 24

    init(_ session: PanelSession) {
        self.session = session
        state = session.preferences
        let model = session.model
        let wifi = model.wifiRecovery
        records = model.rememberedNetworks
        labels = model.networkLabels
        currentID = model.currentRememberedNetworkID
        selectedIDs = wifi.selectedNetworkIDs
        autoJoin = wifi.autoJoinEnabled
        allowedIDs = Set(wifi.allowedNetworks.map(\.id))
        canEdit = model.permitsLocalUIChanges
        unavailable = model.networkLabelsUnavailable
        addAction = session.addNetworkAction
        canAdd = addAction != nil && session.mayEdit && (addAction == .once || model.canVerifyAndRememberNetwork)
        revision = model.networkRevision
    }
    private var selected: String? {
        guard let id = state.selectedNetwork, records.contains(where: { $0.id == id }) else { return nil }
        return id
    }

    var body: some View {
        ChoiceBox {
            if records.isEmpty {
                Hint(SharedCopy.t("workspace.panel.emptyNetworks")).padding(10)
            } else {
                List(records, selection: $state.selectedNetwork) { record in
                    networkRow(record).tag(record.id)
                        .frame(minHeight: rowHeight)
                        .listRowInsets(EdgeInsets(top: 0, leading: 0, bottom: 0, trailing: 0))
                }
                .listStyle(.plain).scrollContentBackground(.hidden)
                .alternatingRowBackgrounds(.enabled)
                .environment(\.defaultMinListRowHeight, rowHeight)
                .frame(height: min(150, CGFloat(records.count) * rowHeight + 1))
                .onKeyPress(.return) {
                    if let id = selected, !editing { beginRename(id); return .handled }
                    return .ignored
                }
                .onKeyPress(.escape) {
                    guard !editing, let draft = state.networkNameDraft else { return .ignored }
                    state.finishRename(draft, save: false)
                    return .handled
                }
                .onDeleteCommand { if let id = selected, !editing { remove(id) } }
                .accessibilityLabel(SharedCopy.t("workspace.panel.trusted"))
            }
        } tools: {
            if let action = addAction {
                let once = action == .once
                SmallSymbol(symbol: .plus, title: once ? action.label : SharedCopy.t("workspace.panel.permitCurrent"), size: 12, height: 20) {
                    session.addNetwork(action, revision: revision)
                }
                .disabled(!canAdd)
                .accessibilityIdentifier(once ? "settings.allowOnce" : "settings.remember")
            }
            SmallSymbol(symbol: .minus, title: SharedCopy.t("internet.remove"), size: 12, height: 20) { if let id = selected { remove(id) } }
                .disabled(selected == nil || !canEdit)
            Color.panelHair.frame(width: 0.5, height: 18)
            PanelMenuButton(SharedCopy.t("workspace.panel.manageNetworks"), .icon(.more, height: 20), options: [
                PanelOption(SharedCopy.t("memory.rename"), enabled: selected != nil && !unavailable) {
                    if let id = selected { beginRename(id) }
                },
                PanelOption(SharedCopy.t("workspace.panel.forgetAll")) {
                    session.owner?.confirm(title: SharedCopy.t("workspace.panel.forgetAllTitle"), detail: SharedCopy.t("workspace.panel.forgetAllDetail"),
                                            action: SharedCopy.t("workspace.panel.forgetAllAction"), destructive: true) {
                        model.forgetAllNetworks()
                    }
                }
            ])
            .disabled(!canEdit || records.isEmpty)
            Spacer(minLength: 2)
            if let id = selected, allowedIDs.contains(id) {
                Toggle(SharedCopy.t("workspace.panel.include"), isOn: Binding(get: { wifi.selectedNetworkIDs.contains(id) },
                                                 set: { wifi.setNetworkSelected(id, selected: $0) }))
                    .toggleStyle(PanelToggle(compact: true))
                    .disabled(!canEdit)
                    .padding(.trailing, 7)
            }
        }
    }

    @ViewBuilder private func networkRow(_ record: MemoryRecord) -> some View {
        if let draft = state.networkNameDraft, draft.id == record.id {
            @Bindable var draft = draft
            let placeholder = SharedCopy.t("workspace.panel.alias")
            HStack(spacing: 2) {
                TextField(placeholder, text: $draft.name, prompt: Text(placeholder).foregroundColor(.panelFaint))
                    .accessibilityLabel(SharedCopy.t("memory.renameTitle"))
                    .focused($editing)
                    .onAppear {
                        guard focusNewName else { return }
                        focusNewName = false
                        editing = true
                    }
                    .onSubmit { state.finishRename(draft, save: true) }
                    .onExitCommand { state.finishRename(draft, save: false) }
                SmallSymbol(symbol: .check, title: SharedCopy.t("memory.nameSave"), size: 12, height: 20) {
                    state.finishRename(draft, save: true)
                }
                .disabled(!canEdit || unavailable || NetworkLabels.cleanName(draft.name).isEmpty)
                SmallSymbol(symbol: .close, title: SharedCopy.t("memory.nameCancel"), size: 12, height: 20) {
                    state.finishRename(draft, save: false)
                }
            }
            .background(Color(nsColor: .textBackgroundColor), in: RoundedRectangle(cornerRadius: 4))
        } else {
            HStack(spacing: 6) {
                Text(labels.displayName(for: record.id)).panelFont(13).lineLimit(1).truncationMode(.middle)
                Spacer(minLength: 3)
                let kind = labels.entries[record.id]?.kind.rawValue ?? "other"
                let found = autoJoin && selectedIDs.contains(record.id)
                Text(SharedCopy.t("memory.kind." + kind) + (found ? SharedCopy.t("workspace.panel.willFind") : ""))
                    .panelFont(11).foregroundStyle(Color.panelMuted)
            }
            .contentShape(Rectangle())
            .help(model.rememberedNetworkDetail(for: record) + "\n" + SharedCopy.f("memory.verified", [
                "date": Date(timeIntervalSince1970: record.verified).formatted(date: .abbreviated, time: .shortened)
            ]))
            .simultaneousGesture(TapGesture(count: 2).onEnded { beginRename(record.id) })
            .accessibilityAction(named: SharedCopy.t("memory.rename")) { beginRename(record.id) }
        }
    }

    private func beginRename(_ id: String) {
        let previous = state.renaming
        state.beginRename(id)
        guard let active = state.renaming else { return }
        if active == previous { editing = true }
        else { focusNewName = true }
    }

    private func remove(_ id: String) {
        guard model.permitsLocalUIChanges else { return }
        session.owner?.confirm(title: SharedCopy.f("workspace.panel.removeTitle", ["name": model.rememberedNetworkDisplayName(for: id)]),
                                detail: SharedCopy.t("workspace.panel.removeDetail"), action: SharedCopy.t("internet.remove"), destructive: true) {
            model.forgetNetwork(id: id)
        }
    }
}

private struct ProbeOptions: View {
    @ObservedObject var model: AppModel
    @FocusState private var focused: ConnectivityProbeMode?

    var body: some View {
        let choices = [ConnectivityProbeMode.quick, .complete]
        VStack(alignment: .leading, spacing: 6) {
            ForEach(choices, id: \.self) { mode in
                Toggle(mode == .quick ? SharedCopy.t("workspace.panel.quick") : SharedCopy.t("workspace.panel.complete"),
                       isOn: Binding(get: { model.probeMode == mode }, set: { if $0 { model.setProbeMode(mode) } }))
                    .toggleStyle(PanelToggle(look: .radio))
                    .focused($focused, equals: mode)
                    .onKeyPress(keys: [.upArrow, .downArrow, .leftArrow, .rightArrow]) { _ in
                        let next: ConnectivityProbeMode = mode == .quick ? .complete : .quick
                        model.setProbeMode(next)
                        focused = next
                        return .handled
                    }
            }
        }
        .accessibilityRepresentation {
            Picker(SharedCopy.t("probe.label"), selection: Binding(get: { model.probeMode }, set: model.setProbeMode)) {
                Text(SharedCopy.t("workspace.panel.quick")).tag(ConnectivityProbeMode.quick)
                Text(SharedCopy.t("workspace.panel.complete")).tag(ConnectivityProbeMode.complete)
            }.pickerStyle(.radioGroup)
        }
    }
}

// Keep text input and feedback changes outside the list of normalized URLs.
private struct WebsiteRows: View {
    let model: AppModel
    @Bindable var state: PanelPreferences
    let targets: [WebsiteTarget]
    let editable: Bool
    let websiteRow: CGFloat

    var body: some View {
        List(targets, selection: $state.selectedWebsite) { target in
            Toggle(isOn: Binding(get: { target.enabled }, set: { model.setWebsiteEnabled(target.id, enabled: $0) })) {
                Text(target.displayName).panelFont(13).lineLimit(1).truncationMode(.middle)
            }
            .frame(minHeight: websiteRow).padding(.horizontal, 8).help(target.url)
            .accessibilityIdentifier("website.toggle")
            .disabled(!editable)
            .tag(target.id)
            .listRowInsets(EdgeInsets(top: 0, leading: 0, bottom: 0, trailing: 0))
        }
        .listStyle(.plain).scrollContentBackground(.hidden).alternatingRowBackgrounds(.enabled)
        .environment(\.defaultMinListRowHeight, websiteRow)
        .frame(height: min(150, CGFloat(targets.count) * websiteRow + 1))
        .accessibilityLabel(SharedCopy.t("records.detail.sites"))
    }
}

private struct ProbeForm: View {
    @ObservedObject var session: PanelSession
    @ObservedObject var model: AppModel
    @Bindable var state: PanelPreferences
    @ScaledMetric private var websiteRow: CGFloat = 24

    init(_ session: PanelSession) {
        self.session = session
        model = session.model
        state = session.preferences
    }

    var body: some View {
        PreferenceRow(SharedCopy.t("probe.label")) {
            ProbeOptions(model: model)
            .disabled(!model.permitsLocalUIChanges || model.busy)
            .accessibilityIdentifier("settings.probe")
            .annotate(.probe, session)
        }
        PreferenceRow(SharedCopy.t("workspace.panel.background")) {
            Toggle(SharedCopy.t("workspace.panel.observeWhenOff"), isOn: Binding(get: { session.backgroundChecks }, set: session.setBackground))
                .disabled(!model.permitsLocalUIChanges)
            if model.monitoringMode == .observe { Hint(SharedCopy.t("workspace.panel.confirmManual")) }
        }
        PreferenceRow(SharedCopy.t("records.detail.sites")) {
            websites
            if let error = model.websiteConfigurationError {
                Hint(error)
            } else if model.customWebsiteTargets.count >= WebsiteTarget.maximumCount {
                Hint(SharedCopy.t("workspace.panel.fullList"))
            } else if model.selectedWebsiteCount > 3 {
                Hint(SharedCopy.t("workspace.panel.websitesHint"))
            }
        }.padding(.top, 12)
        if !model.customWebsiteTargets.isEmpty {
            PreferenceRow(SharedCopy.t("workspace.panel.route")) {
                let title: (WebsiteProbeStrategy) -> String = {
                    $0 == .system ? SharedCopy.t("workspace.panel.systemAccess") : SharedCopy.t("workspace.panel.directAccess")
                }
                PanelMenuButton(SharedCopy.t("workspace.panel.route"), .choice(title(model.customWebsiteStrategy)),
                                options: PanelOption.choices(WebsiteProbeStrategy.allCases, selected: model.customWebsiteStrategy,
                                                             label: title, select: model.setWebsiteStrategy))
                    .fixedSize().disabled(!model.canEditWebsiteTargets)
                    .help(SharedCopy.t("workspace.panel.webpages"))
            }
        }
        PreferenceRow(SharedCopy.t("workspace.panel.client")) {
            Button(SharedCopy.t("workspace.panel.direct")) { state.direct = true }.accessibilityIdentifier("settings.direct")
        }.padding(.top, 12)
    }

    private func add() {
        guard model.canEditWebsiteTargets, !state.websiteInput.isEmpty else { return }
        if model.addWebsite(state.websiteInput) {
            state.websiteInput = ""
            state.selectedWebsite = model.customWebsiteTargets.last?.id
        }
    }
    private func remove() {
        guard let id = state.selectedWebsite, model.canEditWebsiteTargets else { return }
        model.removeWebsite(id)
        if !model.customWebsiteTargets.contains(where: { $0.id == id }) { state.selectedWebsite = nil }
    }

    private var websites: some View {
        ChoiceBox {
            if model.customWebsiteTargets.isEmpty {
                Hint(SharedCopy.t("workspace.panel.checkSelected")).padding(.horizontal, 8).frame(minHeight: 48)
            } else {
                WebsiteRows(model: model, state: state, targets: model.customWebsiteTargets,
                            editable: model.canEditWebsiteTargets, websiteRow: websiteRow)
                    .onDeleteCommand { remove() }
            }
        } tools: {
            let placeholder = SharedCopy.t("workspace.panel.addWebsite")
            TextField(placeholder, text: $state.websiteInput, prompt: Text(placeholder).foregroundColor(.panelFaint))
                .textFieldStyle(.plain).panelFont(12).padding(.leading, 8)
                .accessibilityIdentifier("website.input")
                .onSubmit(add)
                .onChange(of: state.websiteInput) { _, _ in
                    if model.websiteConfigurationError != nil { model.websiteConfigurationError = nil }
                }
            SmallSymbol(symbol: .plus, title: SharedCopy.t("internet.add"), size: 12, height: 20, action: add)
                .disabled(state.websiteInput.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty ||
                          model.customWebsiteTargets.count >= WebsiteTarget.maximumCount || !model.canEditWebsiteTargets)
            Color.panelHair.frame(width: 0.5, height: 18)
            SmallSymbol(symbol: .minus, title: SharedCopy.t("internet.remove"), size: 12, height: 20, action: remove)
                .disabled(state.selectedWebsite == nil || !model.canEditWebsiteTargets)
            Color.panelHair.frame(width: 0.5, height: 18)
            PanelMenuButton(SharedCopy.t("internet.presets.title"), .icon(.down, height: 20),
                            options: WebsitePresetPresentation.items.map { preset in
                PanelOption(SharedCopy.t(preset.titleKey(added: model.hasWebsitePreset(key: preset.key))),
                            enabled: model.canAddWebsitePreset(key: preset.key)) {
                    if model.addWebsitePreset(key: preset.key) { state.selectedWebsite = model.customWebsiteTargets.last?.id }
                }
            })
            .accessibilityIdentifier("website.presets")
            .padding(.trailing, 4)
        }
        .disabled(!model.permitsLocalUIChanges)
    }
}

private struct UpdatePreferences: View {
    @ObservedObject var session: PanelSession
    private var updates: ApplicationUpdates { session.updates }
    private var ready: Bool { session.readyToInstall }
    private var canRestart: @MainActor () -> Bool {
        { [weak session] in
            guard let session, session.readyToInstall, session.preferences.tab == .general else { return false }
            return NSApp.modalWindow == nil && !NSApp.windows.contains { $0.attachedSheet != nil }
        }
    }

    var body: some View {
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 9) { controls }.fixedSize()
            VStack(alignment: .leading, spacing: 6) { controls }
        }
        .disabled(!updates.permitted)
        .onAppear { session.owner?.refreshNotificationAccess() }
        .onReceive(NotificationCenter.default.publisher(for: NSApplication.didBecomeActiveNotification)) { _ in
            session.owner?.refreshNotificationAccess()
        }
        if let item = updates.release, updates.phase == .ready || updates.phase == .available {
            VStack(alignment: .leading, spacing: 5) {
                HStack(spacing: 8) {
                    Text(SharedCopy.f(updates.phase == .ready ? "workspace.updates.ready" : "workspace.updates.found",
                                      ["version": item.version.text])).fontWeight(.medium)
                    Hint(ByteCountFormatter.string(fromByteCount: Int64(item.count), countStyle: .file))
                }
                ForEach(item.changes.indices, id: \.self) { index in
                    Text(verbatim: item.changes[index]).panelFont(12).fixedSize(horizontal: false, vertical: true)
                }
                if updates.phase == .available { Hint(SharedCopy.t("workspace.updates.reopen")) }
            }
            .padding(.vertical, 3)
        }
        ViewThatFits(in: .horizontal) {
            HStack(spacing: 9) { actions }.fixedSize()
            VStack(alignment: .leading, spacing: 6) { actions }
        }
        .disabled(!updates.permitted)
        switch updates.phase {
        case .failed: Hint(SharedCopy.t("workspace.updates.failed"))
        case .unavailable: Hint(SharedCopy.t("workspace.updates.unavailable"))
        case .rejected: Hint(SharedCopy.t("workspace.updates.rejected"))
        case .needsMove: Hint(SharedCopy.t("workspace.updates.move"))
        case .retryInstall: Hint(SharedCopy.t("workspace.updates.retryInstall"))
        case .ready where !ready: Hint(SharedCopy.t("workspace.updates.wait"))
        default: EmptyView()
        }
    }

    @ViewBuilder private var controls: some View {
        Toggle(SharedCopy.t("workspace.updates.auto"), isOn: Binding(get: { updates.automatic }, set: updates.setAutomatic))
            .help(SharedCopy.t("workspace.updates.frequency"))
        if updates.automatic {
            if session.bannerAccess == .settings {
                Button(SharedCopy.t("workspace.updates.settings")) {
                    if let url = URL(string: "x-apple.systempreferences:com.apple.Notifications-Settings.extension?id=local.SZUConnect.mac") {
                        NSWorkspace.shared.open(url)
                    }
                }
                .help(SharedCopy.t("workspace.updates.enableBanners"))
            } else {
                Button(SharedCopy.t(session.bannerAccess == .ask ? "workspace.updates.authorize" : "workspace.updates.test")) {
                    session.owner?.testUpdateNotice()
                }
                .disabled(session.testingNotification || session.bannerAccess == .unknown)
                .accessibilityIdentifier("updates.testNotification")
            }
        }
    }

    @ViewBuilder private var actions: some View {
        switch updates.phase {
        case .checking, .downloading, .verifying, .installing:
            ProgressView().controlSize(.small)
            switch updates.phase {
            case .checking: Hint(SharedCopy.t("workspace.updates.checking"))
            case .downloading(let value): Hint(SharedCopy.f("workspace.updates.downloading", ["percent": String(value)]))
            case .installing: Hint(SharedCopy.t("workspace.updates.installing"))
            default: Hint(SharedCopy.t("workspace.updates.verifying"))
            }
            Button(SharedCopy.t("workspace.updates.cancel"), action: updates.cancel)
        case .available:
            if let item = updates.release {
                Button(SharedCopy.t("workspace.updates.download")) {
                    updates.downloadAndInstall(whenReady: canRestart)
                }
                .buttonStyle(PanelButtonStyle(prominent: true))
                .accessibilityIdentifier("updates.downloadAndInstall")
                Link(SharedCopy.t("workspace.updates.notes"), destination: item.notes)
            }
        case .ready:
            Button(SharedCopy.t("workspace.updates.install")) {
                updates.install(whenReady: canRestart)
            }
            .buttonStyle(PanelButtonStyle(prominent: true))
            .disabled(!ready)
            Button(SharedCopy.t("workspace.updates.cancel"), action: updates.cancel)
        default:
            Button(SharedCopy.t("workspace.updates.check")) { updates.check() }
            if [.failed, .unavailable, .rejected, .needsMove, .retryInstall].contains(updates.phase) {
                if let link = updates.release?.notes ?? URL(string: SharedLinks.projectURL + "/releases") {
                    Link(SharedCopy.t("workspace.updates.manual"), destination: link)
                }
            } else {
                Hint(SharedCopy.f(updates.phase == .latest ? "workspace.updates.latest" : "workspace.updates.current",
                                  ["version": AppBuildInfo.version]))
            }
        }
    }
}


private struct GeneralForm: View {
    @ObservedObject var session: PanelSession
    @ObservedObject var model: AppModel
    @ObservedObject var report: DiagnosticReportExportCoordinator
    @Binding var uninstall: Bool

    init(session: PanelSession, uninstall: Binding<Bool>) {
        self.session = session
        model = session.model
        report = session.report
        _uninstall = uninstall
    }

    var body: some View {
        PreferenceRow(SharedCopy.t("settings.appearance.title")) {
            PanelMenuButton(SharedCopy.t("settings.appearance.title"), .choice(session.appearance.title),
                            options: PanelOption.choices(AppearancePreference.allCases, selected: session.appearance,
                                                         label: { $0.title }, select: session.changeAppearance))
                .fixedSize().disabled(!model.permitsLocalUIChanges)
        }
        PreferenceRow(SharedCopy.t("workspace.panel.startup")) {
            Toggle(SharedCopy.t("workspace.panel.loginItem"), isOn: Binding(get: { model.launchAtLogin }, set: model.setLaunchAtLogin))
                .disabled(model.userInterfaceDefaults == nil)
            Toggle(SharedCopy.t("workspace.panel.dock"), isOn: Binding(get: { model.alwaysShowDockIcon }, set: model.setAlwaysShowDockIcon))
                .disabled(!model.permitsLocalUIChanges || !model.dockPreferenceAvailable)
            if let error = model.dockVisibilityError { Hint(error) }
        }
        PreferenceRow(SharedCopy.t("workspace.panel.notifications")) {
            Toggle(SharedCopy.t("workspace.panel.notifyAction"), isOn: Binding(get: { session.alertsEnabled }, set: { session.owner?.requestNotifications($0) }))
                .disabled(!session.allowsNotifications)
        }
        PreferenceRow(SharedCopy.t("workspace.updates.title")) {
            UpdatePreferences(session: session)
        }
        PreferenceRow(SharedCopy.t("action.help")) {
            ViewThatFits(in: .horizontal) {
                HStack(spacing: 7) { supportButtons }.fixedSize()
                VStack(alignment: .leading, spacing: 6) { supportButtons }
            }
        }.padding(.top, 12)
        PreferenceRow(SharedCopy.t("workspace.panel.data")) {
            if report.state == .preparing || report.state == .stopping {
                Button(SharedCopy.t("records.cancelExport")) { session.cancelExport() }.disabled(report.state == .stopping)
            } else {
                Button(SharedCopy.t("workspace.panel.exportReport")) { session.chooseExport() }.disabled(model.isMaintaining || report.state == .choosing)
            }
            Button(SharedCopy.t("workspace.panel.deleteAccount")) { deleteAccount() }
                .accessibilityIdentifier("settings.delete")
                .disabled(!model.hasSavedCredentials || !model.permitsLocalUIChanges)
            if let result = model.credentialsDeletionMessage { Hint(result) }
            let needsReview = PanelController.quitAction(session, fromMenu: false) != .proceed
            Button(SharedCopy.t("workspace.panel.uninstall")) { uninstall = true }
                .disabled(!model.canUninstallApplication || needsReview)
                .help(needsReview ? SharedCopy.t("workspace.updates.wait") : SharedCopy.t("uninstall.detail"))
                .accessibilityIdentifier("settings.uninstall")
        }.padding(.top, 12)
    }

    @ViewBuilder private var supportButtons: some View {
        Button(SharedCopy.t("workspace.walkthrough.launch")) { session.walkthrough.start() }
            .accessibilityIdentifier("settings.walkthrough")
            .annotate(.general, session)
        Button(SharedCopy.t("workspace.panel.guide")) { session.owner?.openUtility(.help) }
        Button(SharedCopy.t("about.title")) { session.owner?.openUtility(.about) }
            .accessibilityIdentifier("settings.about")
    }

    private func deleteAccount() {
        session.owner?.confirm(title: SharedCopy.t("workspace.panel.deleteTitle"), detail: SharedCopy.t("workspace.panel.deleteDetail"),
                               action: SharedCopy.t("workspace.panel.delete"), destructive: true) {
            Task { @MainActor in
                guard model.permitsLocalUIChanges else { return }
                await model.deleteSavedCredentials()
                if !model.hasSavedCredentials && !model.credentialsDeletionFailed {
                    session.draft.load(model)
                    session.hideForm()
                }
            }
        }
    }
}
#endif
