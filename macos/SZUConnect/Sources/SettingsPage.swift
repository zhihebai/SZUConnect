#if os(iOS)
import SwiftUI

struct SettingsPage: View {
    @EnvironmentObject private var model: AppModel
    let page: AppPage
    let open: (DashboardDestination) -> Void
    @Binding var appearance: String
    @State private var renamingNetwork: MemoryRecord?
    @State private var forgettingNetwork: MemoryRecord?
    @State private var confirmingForgetAll = false
    @State private var networkName = ""

    var body: some View {
        PageScroll(maxWidth: 610) {
            if model.sessionReadOnly {
                Text(SharedCopy.t("settings.readOnlyLaunch")).font(.callout).foregroundStyle(.secondary)
            }
            if page == .memories { memories } else { general }
        }
        .alert(SharedCopy.t("memory.forgetAll"), isPresented: $confirmingForgetAll) {
            Button(SharedCopy.t("memory.forgetAll"), role: .destructive) { forgetAll() }
            Button(SharedCopy.t("action.cancel"), role: .cancel) { confirmingForgetAll = false }
        } message: { Text(SharedCopy.t("memory.forgetAllConfirmDetail")) }
        .alert(SharedCopy.t("memory.forget"), isPresented: Binding(
            get: { forgettingNetwork != nil },
            set: { if !$0 { forgettingNetwork = nil } }
        ), presenting: forgettingNetwork) { record in
            Button(SharedCopy.t("memory.forget"), role: .destructive) { forget(record) }
            Button(SharedCopy.t("action.cancel"), role: .cancel) { forgettingNetwork = nil }
        } message: { record in
            Text(SharedCopy.f("memory.forgetConfirmDetail", ["name": model.rememberedNetworkDisplayName(for: record.id)]))
        }
        .sheet(item: $renamingNetwork) { record in
            VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
                Text(SharedCopy.t("memory.renameTitle")).font(AppFont.headline)
                renameContent(record)
                HStack { Spacer(); renameActions(record) }
            }
            .padding(SharedTokens.spaceL)
            .frame(minWidth: 300, idealWidth: 380)
        }
    }

    private func forget(_ record: MemoryRecord) {
        guard !model.sessionReadOnly, !model.isMaintaining else { return }
        model.forgetNetwork(id: record.id)
        forgettingNetwork = nil
    }

    private func forgetAll() {
        guard !model.sessionReadOnly, !model.isMaintaining else { return }
        model.forgetAllNetworks()
        confirmingForgetAll = false
    }

    @ViewBuilder private func renameContent(_ record: MemoryRecord) -> some View {
        Text(SharedCopy.t("memory.renameDetail"))
            .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
            .fixedSize(horizontal: false, vertical: true)
        TextField(SharedCopy.t("memory.namePlaceholder"), text: $networkName)
            .textFieldStyle(.roundedBorder).onSubmit { saveName(record) }
            .accessibilityLabel(SharedCopy.t("memory.renameTitle"))
            .accessibilityIdentifier("memory.rename.name")
        Text(SharedCopy.t("memory.namesPrivacy"))
            .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            .fixedSize(horizontal: false, vertical: true)
        if let error = model.networkNameError { Banner(tone: "warning", title: error) }
    }

    @ViewBuilder private func renameActions(_ record: MemoryRecord) -> some View {
        Button(SharedCopy.t("memory.nameCancel")) { renamingNetwork = nil }
            .keyboardShortcut(.cancelAction).accessibilityIdentifier("memory.rename.cancel")
        Button(SharedCopy.t("memory.nameSave")) { saveName(record) }
            .keyboardShortcut(.defaultAction).buttonStyle(.borderedProminent)
            .disabled(NetworkLabels.cleanName(networkName).isEmpty || model.sessionReadOnly || model.isMaintaining)
            .accessibilityIdentifier("memory.rename.save")
    }

    private var general: some View {
        VStack(alignment: .leading, spacing: 18) {
            FlowLayout(spacing: SharedTokens.spaceM) {
                SectionTitle(text: SharedCopy.t("settings.appearance.title"))
                Picker(SharedCopy.t("settings.appearance.title"), selection: $appearance) {
                    ForEach(AppearancePreference.allCases) { Text($0.title).tag($0.rawValue) }
                }
                .pickerStyle(.segmented)
                .labelsHidden()
                .accessibilityIdentifier("settings.appearance")
            }
            Divider()
            SectionTitle(text: SharedCopy.t("workspace.controlMode"))
            VStack(alignment: .leading, spacing: 3) {
                row(.account, symbol: "person", value: model.hasUnsavedCredentialChanges ? SharedCopy.t("account.unsaved") : nil)
                row(.recovery, symbol: "arrow.triangle.2.circlepath", value: model.monitoringMode == .recover ? nil : model.monitoringMode.title)
                row(.memories, symbol: "checkmark.shield", value: String(model.rememberedNetworks.count))
                row(.websites, symbol: "globe", value: String(model.customWebsiteTargets.count))
            }
            Divider()
            FlowLayout(spacing: 12) { helpButtons }.tourTarget(.help)
        }
    }

    private func row(_ item: AppPage, symbol: String, value: String?) -> some View {
        Button {
            switch item {
            case .account: open(.account)
            case .recovery: open(.recovery)
            case .memories: open(.memories)
            case .wifiRecovery: open(.wifiRecovery)
            case .websites: open(.websites)
            default: break
            }
        } label: {
            HStack(spacing: 10) {
                Image(systemName: symbol).foregroundStyle(.secondary).frame(width: 20)
                Text(SharedCopy.t(item.titleKey)).font(.body)
                if let value { Text(value).font(.callout).foregroundStyle(Color.token("textSecondary")) }
                Image(systemName: "chevron.right").font(.caption.bold()).foregroundStyle(.tertiary)
            }
            .frame(maxWidth: .infinity, minHeight: 32, alignment: .leading).contentShape(Rectangle())
        }
        .buttonStyle(.plain).accessibilityIdentifier("settings." + item.rawValue)
    }

    private var memories: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
            HStack(spacing: 4) {
                SectionTitle(text: SharedCopy.t("memory.title"))
                InfoButton(topic: "memory")
            }
            if model.memoryUnreadable { Banner(tone: "warning", title: SharedCopy.t("memory.unreadable")) }
            if model.rememberedNetworks.isEmpty {
                Text(SharedCopy.t("memory.none")).font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
            } else {
                VStack(alignment: .leading, spacing: 14) {
                    FlowLayout(spacing: SharedTokens.spaceM) {
                        Text(SharedCopy.f("memory.count", ["count": String(model.rememberedNetworks.count)])).font(AppFont.bodyStrong)
                        Button(SharedCopy.t("memory.forgetAll"), role: .destructive) { confirmingForgetAll = true }
                            .disabled(model.sessionReadOnly || model.isMaintaining)
                            .accessibilityIdentifier("memory.forgetAll.open")
                    }
                    if !model.rememberedNetworkSameNameNoticeIDs.isEmpty {
                        Text(SharedCopy.t("memory.networkScopeDetail"))
                            .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                            .fixedSize(horizontal: false, vertical: true)
                            .accessibilityIdentifier("settings.memory.networkScopeDetail")
                    }
                    ForEach(model.rememberedNetworks) { record in
                        HStack(spacing: SharedTokens.spaceS) {
                            AppIcon(name: "shield-check", size: 18, color: .token("accent"))
                            VStack(alignment: .leading, spacing: 2) {
                                Text(model.rememberedNetworkDisplayName(for: record.id))
                                    .font(AppFont.callout.weight(.medium))
                                    .fixedSize(horizontal: false, vertical: true)
                                    .accessibilityIdentifier("memory.name." + record.id)
                                Text(model.rememberedNetworkDetail(for: record))
                                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                                    .fixedSize(horizontal: false, vertical: true)
                                    .accessibilityIdentifier("memory.detail." + record.id)
                                Text(SharedCopy.f("memory.verified", ["date": Date(timeIntervalSince1970: record.verified).formatted(date: .abbreviated, time: .shortened)]))
                                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                            }
                            Spacer(minLength: 0)
                            Menu {
                                Button(SharedCopy.t("memory.rename")) {
                                    networkName = model.networkLabels.entries[record.id]?.displayName ?? ""
                                    renamingNetwork = record
                                }
                                .disabled(model.networkLabelsUnavailable)
                                Button(SharedCopy.t("memory.forget"), role: .destructive) { forgettingNetwork = record }
                            } label: {
                                Text(SharedCopy.t("memory.manage"))
                                    .font(AppFont.callout)
                                    .frame(minHeight: 32)
                                    .contentShape(Rectangle())
                            }
                            .fixedSize()
                            .disabled(model.sessionReadOnly)
                            .accessibilityLabel(SharedCopy.t("memory.manage") + "：" + model.rememberedNetworkDisplayName(for: record.id))
                            .accessibilityIdentifier("memory.manage." + record.id)
                        }
                        .frame(maxWidth: .infinity, alignment: .leading)
                        .accessibilityElement(children: .contain)
                    }
                }
                if model.hasUnnamedRememberedNetworks {
                    Text(SharedCopy.t("memory.legacyName"))
                        .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                }
            }
            if let error = model.networkNameError { Banner(tone: "warning", title: error) }
            if !model.rememberedNetworks.isEmpty {
                Text(SharedCopy.t("memory.entry.explanation"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                Text(SharedCopy.t("memory.namesPrivacy")).font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            }
        }
    }

    private func saveName(_ record: MemoryRecord) {
        guard !model.sessionReadOnly, !model.isMaintaining else { return }
        if model.renameRememberedNetwork(id: record.id, name: networkName) { renamingNetwork = nil }
    }

    @ViewBuilder private var helpButtons: some View {
        ActionButton(title: SharedCopy.t("action.rewatchTutorial"), icon: "sparkles") { open(.tutorial) }
        ActionButton(title: SharedCopy.t("action.help"), icon: "help") { open(.help) }
        ActionButton(title: SharedCopy.t("action.about"), icon: "info") { open(.about) }
    }
}
#endif
