#if os(iOS)
import SwiftUI

struct ProbeModeSelection: View {
    @Binding var selection: ConnectivityProbeMode
    let accessibilityIdentifier: String

    var body: some View {
        HStack(spacing: SharedTokens.spaceS) {
            Picker(SharedCopy.t("probe.label"), selection: $selection) {
                Text(SharedCopy.t("probe.quick.title")).tag(ConnectivityProbeMode.quick)
                Text(SharedCopy.t("probe.complete.title")).tag(ConnectivityProbeMode.complete)
            }
            .pickerStyle(.segmented).labelsHidden().fixedSize()
            .accessibilityIdentifier(accessibilityIdentifier)
            InfoButton(topic: "probe")
        }
        .fixedSize(horizontal: true, vertical: false)
    }
}

struct ConnectionPage: View {
    @EnvironmentObject private var model: AppModel
    let open: (DashboardDestination) -> Void
    let page: AppPage
    @Bindable var state: ConnectionPageState
    var tourInProgress = false
    var wide = false
    @State private var websitePresetFeedback = WebsitePresetFeedback()
    @State private var showPassword = false
    @State private var selectedWebsiteResult: String?
    @State private var identificationCopied = false
    private enum CredentialField: Hashable { case account, password }
    @FocusState private var credentialFocus: CredentialField?
    @FocusState private var websiteFocused: Bool

    var body: some View {
        Group {
            if page == .connection {
                CurrentConnection { snapshot in
                    ConnectionOverview(snapshot: snapshot, open: open, tourInProgress: tourInProgress,
                        selected: Binding(
                            get: { state.routeStop.flatMap(ConnectionRoute.Stop.init(rawValue:)) },
                            set: { state.routeStop = $0?.rawValue }
                        ), wide: wide)
                }
            } else { editor }
        }
        .onChange(of: model.networkRevision) { _, _ in
            selectedWebsiteResult = nil
            identificationCopied = false
        }
        .onChange(of: model.connectivityResultRevision) { _, _ in selectedWebsiteResult = nil }
        .onChange(of: model.isMaintaining) { _, maintaining in
            if maintaining { showPassword = false }
        }
        .onChange(of: model.customWebsiteTargets.count) { _, count in
            if count >= WebsiteTarget.maximumCount { websiteFocused = false }
        }
        .onChange(of: model.hasUnsavedCredentialChanges) { _, draft in
            if !draft { showPassword = false }
        }
        .onAppear {
            if page == .account && !model.sessionReadOnly {
                credentialFocus = state.passwordFocused ? .password : .account
            }
            if page == .websites && model.canEditWebsiteTargets { websiteFocused = true }
        }
        .onChange(of: credentialFocus) { _, field in
            if let field { state.passwordFocused = field == .password }
        }
        .onDisappear {
            showPassword = false
            credentialFocus = nil
            websiteFocused = false
            selectedWebsiteResult = nil
            if page == .connection || page == .recovery { model.cancelPendingManualNetworkRead() }
        }
    }

    private var editor: some View {
        PageScroll(maxWidth: page == .network ? SharedTokens.sizePanelMaxWidth : 610) {
            if let message = model.manualNetworkReadError {
                Banner(tone: "warning", title: message).accessibilityIdentifier("network.manualReadError")
            }
            switch page {
            case .account:
                accountEditor.tourTarget(.account)
            case .recovery:
                recoveryTools(model.presentation).tourTarget(.recovery)
            case .websites:
                websitesEditor.tourTarget(.websites)
            case .network:
                NetworkDetailsView(environmentExpanded: $state.environmentExpanded)
                    .tourTarget(.network)
                websiteSummary
            default: EmptyView()
            }
        }
    }

    private var websiteSummary: some View {
        VStack(alignment: .leading, spacing: 9) {
            Divider()
            HStack(spacing: 8) {
                Text(SharedCopy.t("internet.targets.title")).font(.headline)
                InfoButton(topic: "websites")
                Button(SharedCopy.t("workspace.manage")) { open(.websites) }
                    .accessibilityIdentifier("network.websites")
            }
            Text(SharedCopy.f("internet.targets.summary", ["total": String(model.customWebsiteTargets.count),
                  "enabled": String(model.selectedWebsiteCount)]))
                .font(.callout).foregroundStyle(.secondary).accessibilityIdentifier("websites.summary")
            FlowLayout(spacing: 8) {
                ForEach(model.customWebsiteTargets.filter(\.enabled)) { target in websiteChip(target) }
            }
        }
    }

    @ViewBuilder private func websiteChip(_ target: WebsiteTarget) -> some View {
        let result = model.lastInternetCheck?.websites.first(where: { $0.targetID == target.id })?.result
        let skipped = model.lastInternetCheck?.base.mode == .quick
        let active = model.showsConnectivityProgress
        let text = active ? SharedCopy.t("dashboard.checking") : result?.title ?? SharedCopy.t(skipped ? "dashboard.skipped" : "compat.result.notRun")
        let tone = active ? "busy" : result == nil ? "neutral" : result?.state == .accessible ? "success" : "warning"
        if let result, !active, !model.websiteConfigurationChanged {
            Button { selectedWebsiteResult = target.id } label: {
                resultChip(target.displayName, text: text, tone: tone, showsDetails: true)
            }
            .buttonStyle(.plain)
            .help(SharedCopy.t("website.result.details"))
            .accessibilityLabel(target.displayName + "，" + text + "，" + SharedCopy.t("website.result.details"))
            .accessibilityIdentifier("website.result." + target.id)
            .popover(isPresented: websiteResultIsPresented(for: target.id), arrowEdge: .bottom) {
                WebsiteResultDetails(name: target.displayName, result: result, close: { selectedWebsiteResult = nil })
            }
        } else {
            resultChip(target.displayName, text: text, tone: tone)
        }
    }

    private func websiteResultIsPresented(for targetID: String) -> Binding<Bool> {
        Binding<Bool>(
            get: { selectedWebsiteResult == targetID },
            set: { isPresented in
                if !isPresented { selectedWebsiteResult = nil }
            }
        )
    }

    private func resultChip(_ name: String, text: String, tone: String, showsDetails: Bool = false) -> some View {
        HStack(spacing: 6) {
            AppIcon(name: SharedTokens.tones[tone]?.icon ?? "info", size: 14, color: .tone(tone))
            Text(name).font(AppFont.caption.weight(.semibold)).lineLimit(1).truncationMode(.middle)
            Text(text).font(AppFont.caption).foregroundStyle(Color.token("textSecondary")).lineLimit(1)
            if showsDetails { AppIcon(name: "info", size: 12, color: .token("textSecondary")) }
        }
        .padding(.horizontal, 10)
        .frame(minHeight: SharedTokens.sizeChipHeight)
        .frame(maxWidth: 300)
        .background(Color.token("surfaceMuted"), in: Capsule())
        .accessibilityElement(children: .combine)
    }

    private func recoveryTools(_ p: StatusPresentation) -> some View {
        let setup = ConnectionSetupProgress(networkAvailable: model.networkAvailable,
            hasNetworkMemory: model.recoverySetupHasNetwork,
            accountSaved: model.hasSavedCredentials && !model.hasUnsavedCredentialChanges,
            automatic: model.autoReconnect)
        let readiness = model.readiness
        let recover = model.autoReconnect && !model.sessionReadOnly
        return VStack(alignment: .leading, spacing: 14) {
            HStack(spacing: 5) {
                Text(SharedCopy.t("guard.modeTitle")).font(.headline)
                InfoButton(topic: "auto")
            }
            Picker(SharedCopy.t("guard.modeTitle"), selection: Binding(get: { model.monitoringMode }, set: { model.setMonitoringMode($0) })) {
                ForEach(MonitoringMode.allCases) { Text($0.title).tag($0) }
            }.pickerStyle(.segmented).labelsHidden().fixedSize().disabled(model.sessionReadOnly)
                .accessibilityIdentifier("recovery.mode")
            if !recover && !model.sessionReadOnly {
                Text(model.monitoringMode.caption).font(.callout).foregroundStyle(.secondary)
            }
            if !model.sessionReadOnly, setup.step != .ready {
                ConnectionSetupView(progress: setup, open: open, expanded: $state.setupExpanded)
            }
            if recover {
                FlowLayout(spacing: 12) {
                    Text(SharedCopy.t(readiness.title)).font(.body.weight(.medium))
                    if model.hasSavedCredentials { RecoveryToggle() }
                    if model.autoLoginKey == "limited" && !model.pausedForAutomatic {
                        ActionButton(title: SharedCopy.t("action.resume")) { model.resumeAutomaticRecovery() }
                    }
                }
                reasonBlock(p)
                if model.entrySelectionNeeded {
                    ActionButton(title: SharedCopy.t("account.areaTitle"), kind: .primary) { open(.account) }
                        .accessibilityIdentifier("campus.selectArea")
                }
            }
            Divider()
            HStack(spacing: 5) {
                Text(model.authenticationTargetName ?? model.connectionKindTitle).font(.headline)
                    .fixedSize(horizontal: false, vertical: true)
                InfoButton(topic: "memory")
            }
            Text(SharedCopy.t("env.campusVerification." + model.campusVerificationDisplayState))
                .font(.body).fixedSize(horizontal: false, vertical: true)
            if model.sessionReadOnly {
                Text(SharedCopy.t("settings.readOnlyLaunch")).font(.callout).foregroundStyle(.secondary)
            } else if recover {
                if model.tunnelActive && model.systemPhysicalLabel != nil && model.authenticationTargetName == nil {
                    Text(SharedCopy.t("env.tunnelSeparate")).font(.callout).foregroundStyle(.secondary)
                }
                FlowLayout(spacing: 14) {
                    ForEach(readiness.items) { item in
                        Label(SharedCopy.t(item.key), systemImage: item.tone == "success" ? "checkmark" : "info.circle")
                            .font(.callout).foregroundStyle(Color.tone(item.tone))
                    }
                }
                if model.networkRemembered, ["ready", "awaitingProof"].contains(model.autoLoginKey),
                   model.campusVerificationDisplayState != "confirmed", model.memoryVerificationMessage == nil {
                    Text(SharedCopy.t(model.campusVerificationHintKey)).font(.callout).foregroundStyle(.secondary)
                }
            }
            if model.physicalIdentificationNeeded { physicalIdentificationNotice }
            if !model.sessionReadOnly {
                if !model.networkRemembered, model.currentNetworkAuthorized {
                    Text(SharedCopy.t("memory.sessionTrusted")).font(.callout).foregroundStyle(.secondary)
                }
                if model.area != .teaching && !model.networkRemembered {
                    Text(SharedCopy.t("workspace.trustNote")).font(.callout).foregroundStyle(.secondary)
                }
                FlowLayout(spacing: 10) { memoryActions }
                if let message = model.memoryVerificationMessage {
                    Text(message).font(.callout).accessibilityAddTraits(.updatesFrequently)
                }
                if let hint = rememberHint {
                    Text(hint).font(.callout).foregroundStyle(.secondary)
                }
            }
            Divider()
            FlowLayout(spacing: 16) {
                if setup.step != .account || !state.setupExpanded {
                    Button(SharedCopy.t("account.title")) { open(.account) }.inlineAction()
                        .accessibilityIdentifier("recovery.account")
                }
                Button(SharedCopy.t("memory.title")) { open(.memories) }.inlineAction()
                    .accessibilityIdentifier("recovery.memories")
            }
        }
    }

    private var physicalIdentificationNotice: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            Text(model.physicalIdentificationDetail)
                .font(AppFont.callout).foregroundStyle(Color.tone("warning"))
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("network.identification.reason")
            FlowLayout(spacing: SharedTokens.spaceS) {
                ActionButton(title: SharedCopy.t("env.identification.refresh"), icon: "refresh") {
                    identificationCopied = false
                    model.refreshPhysicalIdentification()
                }
                .disabled(model.networkInformationRefreshing || model.isMaintaining)
                .accessibilityIdentifier("network.identification.refresh")
                ActionButton(title: SharedCopy.t(identificationCopied ? "records.copyDone" : "env.identification.copy"), icon: "copy") {
                    Clipboard.copy(model.diagnosticSummary)
                    identificationCopied = true
                }
                .accessibilityIdentifier("network.identification.copy")
            }
            Text(SharedCopy.t("env.identification.localOnly"))
                .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
            if let feedback = model.networkInformationFeedback {
                Text(feedback).font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("network.identification.feedback")
            }
        }
    }

    @ViewBuilder private func reasonBlock(_ p: StatusPresentation) -> some View {
        if model.prioritizingCampusRecovery, !model.isOnline, !model.campusVerificationInProgress {
            Text(SharedCopy.t("auto.prioritizeCampus"))
                .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
        }
        if model.entrySelectionNeeded {
            Text(SharedCopy.t("campus.entry.bothDetected"))
                .font(AppFont.caption).foregroundStyle(Color.tone("warning"))
                .fixedSize(horizontal: false, vertical: true)
        }
        if let banner = p.banner, !model.entrySelectionNeeded,
           !["banner.readOnly", "banner.loginRejected"].contains(banner.key),
           !(model.networkRemembered && banner.key == "banner.awaitingProof") {
            Banner(tone: banner.tone, title: SharedCopy.t(banner.key + ".title"), detail: SharedCopy.t(banner.key + ".detail"))
        }
        if !model.proofWaitKey.isEmpty && !model.entrySelectionNeeded && !(model.networkRemembered && ["unconfirmed", "tunnel"].contains(model.proofWaitKey)) {
            Text(SharedCopy.t("memory.wait." + model.proofWaitKey)).font(AppFont.caption).foregroundStyle(Color.tone("warning"))
                .fixedSize(horizontal: false, vertical: true)
        }
        if model.cooldownRemaining != nil && !model.isOnline {
            Text(SharedCopy.t("auto.coolingDown.detail")).font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
        }
    }

    @ViewBuilder private var memoryActions: some View {
        if model.networkDecisionPending {
            ActionButton(title: SharedCopy.t("action.cancel"), icon: "x") { model.cancelCurrentOperation() }
        } else if model.physicalIdentificationNeeded {
            EmptyView()
        } else if model.sessionOnlyTrust {
            if model.currentNetworkAuthorized {
                ActionButton(title: SharedCopy.t("action.revokeTrust"), kind: .plain) { model.revokeCurrentNetworkAuthorization() }
            } else {
                ActionButton(title: SharedCopy.t("memory.onceCombination"), icon: "shield-check", kind: .primary) { model.authorizeCurrentNetwork() }
                    .disabled(!model.canTrustCurrentNetwork)
            }
        } else if model.networkRemembered && !model.shouldOfferRememberNetwork {
            ActionButton(title: SharedCopy.t("campus.verify.action"), icon: "shield-check") { model.verifyCurrentCampusService() }
                .disabled(!model.canVerifyCurrentCampusService)
                .accessibilityIdentifier("campus.verify")
            ActionButton(title: SharedCopy.t("memory.forget"), kind: .plain) { model.forgetCurrentNetwork() }
        } else {
            ActionButton(title: SharedCopy.t(model.area == .teaching ? "memory.rememberTeaching" : "memory.remember"), icon: "bookmark") { model.verifyAndRememberCurrentNetwork() }
                .disabled(!model.canVerifyAndRememberNetwork)
                .accessibilityIdentifier("memory.verifyAndRemember")
            if model.currentNetworkAuthorized {
                ActionButton(title: SharedCopy.t("action.revokeTrust"), kind: .plain) { model.revokeCurrentNetworkAuthorization() }
            } else {
                ActionButton(title: SharedCopy.t("memory.once"), kind: .plain) { model.authorizeCurrentNetwork() }
                    .disabled(!model.canTrustCurrentNetwork)
                    .accessibilityIdentifier("memory.trustOnce")
            }
        }
        if model.needsNetworkMemoryUpdate && !model.networkDecisionPending {
            ActionButton(title: SharedCopy.t("memory.forget"), kind: .plain) { model.forgetCurrentNetwork() }
        }
    }

    private var rememberHint: String? {
        guard !model.canVerifyAndRememberNetwork, !model.busy, model.shouldOfferRememberNetwork else { return nil }
        if !model.canTrustCurrentNetwork && model.networkAvailable { return model.trustUnavailableDetail }
        if model.hasMultipleNetworkAttachments && model.authenticationTargetName == nil { return SharedCopy.t("memory.hint.multiple") }
        guard model.networkAvailable, !model.physicalIdentificationNeeded else { return nil }
        switch model.rememberBlocker {
        case "": return nil
        case "unreadable": return SharedCopy.t("memory.unreadable")
        default: return SharedCopy.t("memory.hint." + model.rememberBlocker)
        }
    }

    // MARK: account

    private var accountEditor: some View {
        VStack(alignment: .leading, spacing: 16) {
            HStack(spacing: 5) {
                Text(SharedCopy.t("workspace.onThisMac")).font(.headline)
                InfoButton(topic: "account")
            }
            Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 15) {
                GridRow {
                    Text(SharedCopy.t("account.accountLabel"))
                    accountInput
                }
                GridRow {
                    Text(SharedCopy.t("account.passwordLabel"))
                    passwordInput
                }
                GridRow {
                    Text(SharedCopy.t("account.areaTitle"))
                    HStack(spacing: 4) {
                        Picker(SharedCopy.t("account.areaTitle"), selection: $model.area) {
                            ForEach(CampusArea.allCases) { Text($0.title).tag($0) }
                        }
                        .pickerStyle(.menu).labelsHidden().fixedSize()
                        .accessibilityIdentifier("account.area").disabled(model.sessionReadOnly)
                        InfoButton(topic: "area")
                    }
                }
            }.controlSize(.large)
            .frame(maxWidth: 425, alignment: .leading)
            if model.area == .dormitory {
                Text(SharedCopy.t("area.dormitory.detail")).font(.callout).foregroundStyle(Color.tone("warning"))
            }
            if model.sessionReadOnly {
                Text(SharedCopy.t("settings.readOnlyLaunch")).font(.callout).foregroundStyle(.secondary)
            } else {
                accountDraftState
                Divider()
                Text(SharedCopy.t("account.saveNote")).font(.callout).foregroundStyle(.secondary)
                Text(SharedCopy.t("workspace.accountNote")).font(.callout).foregroundStyle(.secondary)
                if !model.hasUnsavedCredentialChanges && model.hasSavedCredentials && !tourInProgress {
                    Button(SharedCopy.t("workspace.home")) { open(.home) }
                        .accessibilityIdentifier("account.done")
                }
            }
        }
    }

    private var accountInput: some View {
        TextField(SharedCopy.t("account.accountLabel"), text: $model.account, prompt: Text(SharedCopy.t("dashboard.accountPlaceholder")))
            .textContentType(.username).textFieldStyle(.roundedBorder).focused($credentialFocus, equals: .account)
            .accessibilityLabel(SharedCopy.t("account.accountLabel"))
            .accessibilityIdentifier("account.username")
            .disabled(model.sessionReadOnly)
    }

    private var passwordInput: some View {
        HStack(spacing: 4) {
            Group {
                if showPassword { TextField(SharedCopy.t("account.passwordLabel"), text: $model.password) }
                else { SecureField(SharedCopy.t("account.passwordLabel"), text: $model.password) }
            }.textContentType(.password).textFieldStyle(.roundedBorder)
                .focused($credentialFocus, equals: .password)
                .accessibilityLabel(SharedCopy.t("account.passwordLabel"))
                .accessibilityIdentifier("account.password")
                .disabled(model.sessionReadOnly)
            Button { showPassword.toggle() } label: {
                AppIcon(name: showPassword ? "eye-off" : "eye", size: 18)
                    .frame(width: 32, height: 32).contentShape(Rectangle())
            }.buttonStyle(.plain).accessibilityLabel(SharedCopy.t(showPassword ? "action.hidePassword" : "action.showPassword"))
        }
    }

    private var accountDraftState: some View {
        FlowLayout(spacing: 12) {
            if model.hasUnsavedCredentialChanges || !model.hasSavedCredentials {
                Button(SharedCopy.t("action.saveAccount")) { model.saveCredentials() }
                    .buttonStyle(.borderedProminent)
                    .disabled(!model.hasCompleteDraft)
                    .accessibilityIdentifier("account.save")
                if model.hasUnsavedCredentialChanges {
                    Button(SharedCopy.t("action.discard")) { model.revertCredentialDraft() }
                        .accessibilityIdentifier("account.discard")
                }
                Text(SharedCopy.t(model.hasUnsavedCredentialChanges ? "account.unsaved" : "account.notSaved"))
                    .font(.callout).foregroundStyle(.secondary)
            } else {
                Label(SharedCopy.t("account.savedDone"), systemImage: "checkmark.circle")
                    .foregroundStyle(Color.tone("success")).accessibilityIdentifier("account.saved")
            }
        }
    }

    private var websitesEditor: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
            HStack(spacing: 4) {
                Text(SharedCopy.f("internet.targets.summary", ["total": String(model.customWebsiteTargets.count),
                      "enabled": String(model.selectedWebsiteCount)]))
                    .font(.headline).accessibilityIdentifier("websites.summary")
                InfoButton(topic: "websites")
            }
            if model.sessionReadOnly {
                Text(SharedCopy.t("settings.readOnlyLaunch")).font(.callout).foregroundStyle(.secondary)
            }
            if model.probeMode == .quick && model.selectedWebsiteCount > 0 {
                Text(SharedCopy.t("internet.quickSkips")).font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            }
            ForEach(model.customWebsiteTargets) { target in
                HStack(spacing: 8) {
                    Toggle(isOn: Binding(get: { target.enabled }, set: { model.setWebsiteEnabled(target.id, enabled: $0) })) {
                        Text(target.url).font(AppFont.callout)
                            .lineLimit(1).truncationMode(.middle)
                            .help(target.url)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                    .disabled(!model.canEditWebsiteTargets)
                    Button { model.removeWebsite(target.id) } label: {
                        AppIcon(name: "x", size: 16).frame(width: 32, height: 32).contentShape(Rectangle())
                    }.buttonStyle(.plain).disabled(!model.canEditWebsiteTargets)
                        .accessibilityLabel(SharedCopy.t("internet.remove") + " " + target.url)
                }.frame(minHeight: 40)
            }
            if model.customWebsiteTargets.count < WebsiteTarget.maximumCount {
                HStack(spacing: 8) {
                    TextField(SharedCopy.t("internet.addLabel"), text: $state.newWebsite,
                              prompt: Text(SharedCopy.t("internet.addPlaceholder")).foregroundColor(Color.token("textSecondary")))
                        .foregroundStyle(Color.token("textPrimary"))
                        .accessibilityLabel(SharedCopy.t("internet.addLabel"))
                        .accessibilityIdentifier("websites.input")
                        .textFieldStyle(.roundedBorder).focused($websiteFocused).onSubmit(addWebsite).disabled(model.sessionReadOnly)
                    ActionButton(title: SharedCopy.t("internet.add"), icon: "plus", action: addWebsite)
                        .disabled(state.newWebsite.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty || !model.canEditWebsiteTargets)
                }
            }
            websitePresetButtons
            Text(SharedCopy.t("internet.targets.detail"))
                .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
            Divider()
            VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
                HStack(spacing: SharedTokens.spaceXs) {
                    Text(SharedCopy.t("internet.strategy")).font(AppFont.callout.weight(.medium))
                    InfoButton(topic: "websiteStrategy")
                }
                Picker(SharedCopy.t("internet.strategy"), selection: Binding(get: { model.customWebsiteStrategy }, set: { model.setWebsiteStrategy($0) })) {
                    ForEach(WebsiteProbeStrategy.allCases, id: \.self) { Text($0.title).tag($0) }
                }
                .pickerStyle(.segmented).labelsHidden().disabled(!model.canEditWebsiteTargets)
                .accessibilityIdentifier("websites.strategy")
                Text(SharedCopy.t("internet.strategyScope"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                Text(model.customWebsiteStrategy.sharedDetail)
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
            }
            Button(SharedCopy.t("action.viewNetwork")) { open(.network) }
                .accessibilityIdentifier("websites.results")
            if let error = model.websiteConfigurationError {
                Text(error).font(AppFont.caption).foregroundStyle(Color.tone("danger"))
            }
        }
    }

    private var websitePresetButtons: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            Text(SharedCopy.t("internet.presets.title")).font(AppFont.callout.weight(.medium))
            FlowLayout(spacing: SharedTokens.spaceS) {
                ForEach(WebsitePresetPresentation.items) { preset in websitePresetButton(preset) }
            }
            Text(SharedCopy.t("internet.presets.detail"))
                .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
            if let feedback = websitePresetFeedback.messageKey(contains: { model.hasWebsitePreset(key: $0) }) {
                Text(SharedCopy.t(feedback)).font(AppFont.caption).foregroundStyle(Color.tone("success"))
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("websites.presetFeedback")
            }
        }
    }

    private func websitePresetButton(_ preset: WebsitePresetPresentation.Item) -> some View {
        let added = model.hasWebsitePreset(key: preset.key)
        return ActionButton(title: SharedCopy.t(preset.titleKey(added: added)), icon: added ? "check" : "plus") {
            // Presets start unchecked and leave the typed URL intact.
            let saved = model.addWebsitePreset(key: preset.key)
            websitePresetFeedback.record(key: preset.key, succeeded: saved)
        }
        .disabled(!model.canAddWebsitePreset(key: preset.key))
        .help(preset.url)
        .accessibilityIdentifier("websites.preset." + preset.key)
    }

    private func addWebsite() {
        if model.canEditWebsiteTargets && model.addWebsite(state.newWebsite) { state.newWebsite = "" }
    }

}

private struct WebsiteResultDetails: View {
    let name: String
    let result: WebsiteProbeResult
    let close: () -> Void

    private var needsRoutingExplanation: Bool {
        ![.accessible, .cancelled, .invalidInput, .securityPolicy].contains(result.state)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
            Text(name).font(AppFont.headline).textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
            ScrollView {
                VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
                    if let address = result.displayURL {
                        Text(address).font(AppFont.caption).textSelection(.enabled)
                            .fixedSize(horizontal: false, vertical: true)
                    }
                    Text(result.sharedTitle).font(AppFont.headline)
                    Text(result.sharedDetail).font(AppFont.callout)
                    VStack(alignment: .leading, spacing: SharedTokens.spaceXs) {
                        Text(SharedCopy.t("website.result.strategy")).font(AppFont.caption.weight(.semibold))
                        Text(result.strategy.title).font(AppFont.callout)
                        Text(result.strategy.sharedDetail).font(AppFont.callout)
                    }
                    if needsRoutingExplanation {
                        Text(SharedCopy.t("internet.routingWarning.title")).font(AppFont.headline)
                        Text(SharedCopy.t("internet.routingWarning.body")).font(AppFont.callout)
                    }
                    Text(SharedCopy.t("website.result.scope")).font(AppFont.callout)
                }
                .foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
                .frame(maxWidth: .infinity, alignment: .leading)
            }
            .frame(maxHeight: 360)
            HStack {
                Spacer()
                Button(SharedCopy.t("info.close"), action: close).keyboardShortcut(.cancelAction)
            }
        }
        .padding(SharedTokens.spaceL)
        .frame(width: 340)
    }
}

struct PartialLoginWarning: ViewModifier {
    @EnvironmentObject private var model: AppModel
    @Binding var confirmation: AppModel.ForcedLoginConfirmation?

    private var canContinue: Bool {
        confirmation.map(model.canContinueForcedLogin) ?? false
    }

    func body(content: Content) -> some View {
        let captured = confirmation
        let isPresented = Binding(get: { confirmation != nil }, set: { if !$0 { confirmation = nil } })
        content.alert(SharedCopy.t("internet.partial.loginWarning.title"), isPresented: isPresented) {
            Button(SharedCopy.t("internet.partial.loginWarning.cancel"), role: .cancel) {}
                .keyboardShortcut(.defaultAction)
            Button(SharedCopy.t("internet.partial.loginWarning.continue")) { model.connectEvenIfOnline(confirmation: captured) }
                .disabled(!canContinue)
        } message: {
            Text(SharedCopy.t("internet.partial.loginWarning.body"))
        }
        .onChange(of: canContinue) { _, allowed in
            if !allowed { confirmation = nil }
        }
    }
}
#endif
