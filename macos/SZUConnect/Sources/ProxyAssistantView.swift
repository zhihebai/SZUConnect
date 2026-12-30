#if os(macOS)
import AppKit
import Observation
import SwiftUI
import UniformTypeIdentifiers

@MainActor @Observable
final class ProxyAssistantModel {
    enum Client: String, CaseIterable, Identifiable { case verge, v2rayn, party, generic, file; var id: String { rawValue } }
    var client: Client = .verge
    var format = ProxyAssistantFormat.clashScript
    var preview: ProxyAssistantPreview?
    var feedback: String?
    var hasBackup = false
    var selecting = false
    private let files: ProxyAssistantFiles
    private let readOnly: Bool
    private var panel: NSOpenPanel?
    private var revision = 0
    init(readOnly: Bool) {
        self.readOnly = readOnly
        files = ProxyAssistantFiles(directory: ProxyAssistantFiles.defaultDirectory(), readOnly: readOnly)
        if !readOnly { hasBackup = files.hasBackup }
    }
    func invalidate() {
        revision += 1; panel?.cancel(nil); panel = nil; selecting = false; preview = nil; feedback = nil
    }
    func selectFile() {
        guard !readOnly, !selecting else { return }
        invalidate(); selecting = true
        let generation = revision, chosenFormat = format
        let panel = NSOpenPanel(); self.panel = panel
        panel.canChooseDirectories = false; panel.canChooseFiles = true; panel.allowsMultipleSelection = false
        panel.resolvesAliases = false; panel.allowedContentTypes = [.plainText, .json, .yaml, .javaScript]
        panel.allowsOtherFileTypes = true
        panel.begin { [weak self] result in
            guard let self, self.revision == generation else { return }
            self.panel = nil; self.selecting = false
            guard result == .OK, let url = panel.url else { return }
            let access = url.startAccessingSecurityScopedResource(); defer { if access { url.stopAccessingSecurityScopedResource() } }
            do { self.preview = try self.files.preview(url, format: chosenFormat); self.feedback = self.preview?.patch.changes.isEmpty == true ? "proxyAssistant.unchanged" : nil }
            catch { self.failure(error) }
        }
    }
    func save() {
        guard !readOnly, let preview else { return }
        do { try files.save(preview); self.preview = nil; feedback = "proxyAssistant.saved" }
        catch { failure(error) }
        hasBackup = files.hasBackup
    }
    func restore() {
        guard !readOnly else { return }
        preview = nil
        do { try files.restore(); feedback = "proxyAssistant.restored" } catch { failure(error) }
        hasBackup = files.hasBackup
    }
    func discard() {
        guard !readOnly else { return }
        preview = nil
        do { try files.discardBackup(); feedback = "proxyAssistant.backupDiscarded" } catch { failure(error) }
        hasBackup = files.hasBackup
    }
    private func failure(_ error: Error) { feedback = "proxyAssistant.error." + ((error as? ProxyAssistantFailure)?.token ?? "unavailable") }
}

struct ProxyAssistantView: View {
    let readOnly: Bool
    @EnvironmentObject private var app: AppModel
    @Environment(\.dismiss) private var dismiss
    @State private var model: ProxyAssistantModel
    @StateObject private var runner = CompatibilityRunner()
    @State private var proxy: ProxySummary?
    @State private var toolToken: AppModel.CampusDirectToolToken?
    @State private var showInfo = false
    @State private var copied: String?
    @State private var confirmation: Confirmation?
    private enum Confirmation: String, Identifiable { case restore, discard; var id: String { rawValue } }
    init(readOnly: Bool) {
        self.readOnly = readOnly
        _model = State(initialValue: ProxyAssistantModel(readOnly: readOnly))
    }

    private var canEdit: Bool { !readOnly && !app.busy && !app.isMaintaining && !model.selecting && !runner.running }

    var body: some View {
        VStack(alignment: .leading, spacing: 10) {
            HStack {
                Text(SharedCopy.t("workspace.panel.bypass")).panelFont(13, weight: .semibold).accessibilityAddTraits(.isHeader)
                Button { showInfo.toggle() } label: {
                    Image(systemName: "info.circle").frame(width: 22, height: 22)
                }
                .buttonStyle(FlatControl())
                .accessibilityLabel(SharedCopy.t("workspace.panel.comparison"))
                .accessibilityIdentifier("proxyAssistant.info")
                .popover(isPresented: $showInfo) {
                    VStack(alignment: .leading, spacing: 6) {
                        Text(SharedCopy.t("workspace.panel.comparisonInfo"))
                        Text(SharedCopy.t("workspace.panel.comparisonDirect")).foregroundStyle(Color.panelMuted)
                        if model.client == .verge {
                            Text(SharedCopy.t("proxyAssistant.verge.tunSteps"))
                                .panelFont(12, weight: .semibold).padding(.top, 4)
                            Text(SharedCopy.t("proxyAssistant.verge.tunDetail")).textSelection(.enabled)
                        }
                    }
                    .panelFont().foregroundStyle(Color.panelInk).lineSpacing(2)
                    .frame(width: 248, alignment: .leading).fixedSize(horizontal: false, vertical: true)
                    .padding(14)
                    .onExitCommand { showInfo = false }
                }
                Spacer()
                SmallSymbol(symbol: .close, title: SharedCopy.t("action.close"), size: 11, action: close)
                    .accessibilityIdentifier("proxyAssistant.close")
            }
            let proxied = app.systemProxyActive || app.tunnelActive
            Text(SharedCopy.t(proxied ? "workspace.panel.directNeeded" : "workspace.panel.directNotNeeded"))
                .foregroundStyle(proxied ? Color.token("panelOrange") : Color.panelMuted).fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 7) {
                Text(SharedCopy.t("workspace.panel.client")).foregroundStyle(Color.panelMuted)
                let title: (ProxyAssistantModel.Client) -> String = { client in
                    client == .file ? SharedCopy.t("workspace.panel.file") : SharedCopy.t("proxyAssistant.format." + client.rawValue)
                }
                PanelMenuButton(SharedCopy.t("workspace.panel.client"), .choice(title(model.client)),
                                options: PanelOption.choices(ProxyAssistantModel.Client.allCases, selected: model.client,
                                                             label: title, select: select))
                    .fixedSize().disabled(model.selecting)
                .accessibilityIdentifier("proxyAssistant.client")
            }
            VStack(spacing: 0) {
                PanelScroll(limit: 365) {
                    VStack(alignment: .leading, spacing: 9) {
                        if model.client == .file { fileOptions }
                        else { steps }
                        if let feedback = model.feedback {
                            Text(SharedCopy.t(feedback)).fixedSize(horizontal: false, vertical: true)
                                .accessibilityIdentifier("proxyAssistant.feedback")
                        }
                        if let input = runner.input {
                            let results = ProxyAssistantCheckPresentation(campusDirect: input.campusDirect, campusSystem: input.campusSystem,
                                                                        publicDirect: input.publicDirect, publicSystem: input.publicSystem)
                            ProxyAssistantCheckTable(results: results)
                            if let verdict = runner.verdict {
                                Text(SharedCopy.t(results.adviceKey(for: verdict.verdict)))
                                    .accessibilityIdentifier("proxyAssistant.test.advice")
                            }
                        }
                        if readOnly { Text(SharedCopy.t("proxyAssistantMac.readonly")).foregroundStyle(Color.panelMuted).panelFont(11) }
                    }
                    .fixedSize(horizontal: false, vertical: true).lineSpacing(2)
                    .frame(maxWidth: .infinity, alignment: .leading)
                }.id(model.client)
            }
            // Reserve room for the three steps and the tallest inline rules preview.
            // The sheet can still grow for results, feedback and larger text.
            .frame(minHeight: 226, alignment: .topLeading)
            .panelSwitch(trigger: model.client)
            footer
        }
        .buttonStyle(PanelButtonStyle())
        .panelFont().foregroundStyle(Color.panelInk)
        .padding(.horizontal, 18).padding(.top, 14).padding(.bottom, 16)
        .frame(width: 416).background(Color.token("panelSolid"))
        .interactiveDismissDisabled(showInfo || runner.running)
        .onExitCommand {
            if showInfo { showInfo = false }
            else if runner.running { cancelDiagnosis() }
            else { close() }
        }
        .task {
            guard !app.isPreview && app.userInterfaceDefaults != nil else { return }
            proxy = ProxyRules.summarize(ProxySnapshot.readSystem())
            while !Task.isCancelled && !app.isMaintaining {
                do { try await Task.sleep(for: .seconds(5), tolerance: .milliseconds(200)) } catch { return }
                let latest = ProxyRules.summarize(ProxySnapshot.readSystem())
                guard latest == proxy else { close(); return }
            }
        }
        .task(id: copied) {
            guard copied != nil else { return }
            do { try await Task.sleep(for: .seconds(1.5)) } catch { return }
            if !Task.isCancelled { copied = nil }
        }
        .onChange(of: runner.running) { wasRunning, running in
            guard wasRunning, !running, let token = toolToken else { return }
            toolToken = nil
            let result = runner.input?.campusDirect ?? "notRun"
            app.finishCampusDirectToolCheck(token, campusPassed: result == "reachable",
                cancelled: app.isPreview || ["cancelled", "notRun"].contains(result))
        }
        .onChange(of: app.networkRevision) { _, _ in close() }
        .onChange(of: app.tunnelActive) { _, _ in close() }
        .onChange(of: app.isMaintaining) { _, maintaining in if maintaining { close() } }
        .onDisappear { model.invalidate(); cancelDiagnosis() }
        .alert(SharedCopy.t(confirmation == .restore ? "proxyAssistant.restoreTitle" : "proxyAssistant.discardTitle"),
               isPresented: Binding(get: { confirmation != nil }, set: { if !$0 { confirmation = nil } }), presenting: confirmation) { action in
            Button(SharedCopy.t("action.cancel"), role: .cancel) {}
            Button(SharedCopy.t(action == .restore ? "proxyAssistant.restore" : "proxyAssistant.discardTitle"), role: .destructive) {
                guard canEdit && model.hasBackup else { return }
                cancelDiagnosis()
                if action == .restore { model.restore() } else { model.discard() }
            }
        } message: { action in
            Text(SharedCopy.t(action == .restore ? "proxyAssistant.restoreDetail" : "proxyAssistant.discardDetail"))
        }
    }

    private var rules: String {
        switch model.client {
        case .v2rayn: ProxyAssistantConfig.v2raynRules
        case .generic: ProxyAssistantConfig.domain + "\n" + ProxyAssistantConfig.address
        default: ProxyAssistantConfig.rules.joined(separator: "\n")
        }
    }

    @ViewBuilder private var steps: some View {
        let client = model.client
        VStack(alignment: .leading, spacing: 5) {
            ForEach(1...3, id: \.self) { index in
                let line = SharedCopy.t("proxyAssistant." + client.rawValue + ".step" + String(index))
                HStack(alignment: .firstTextBaseline, spacing: 5) {
                    Text(String(index)).foregroundStyle(Color.panelMuted).monospacedDigit().frame(width: 14)
                    Text(line.hasPrefix(String(index) + ". ") ? String(line.dropFirst(3)) : line)
                        .fixedSize(horizontal: false, vertical: true)
                }
            }
        }.accessibilityIdentifier("proxyAssistant.steps")
        if client == .v2rayn {
            ScrollView {
                Text(verbatim: rules).font(.system(size: 11, design: .monospaced)).textSelection(.enabled).padding(8)
                    .frame(maxWidth: .infinity, alignment: .leading)
            }.frame(height: 104).panelField(radius: 6)
        } else {
            VStack(alignment: .leading, spacing: 0) {
                let generic = client == .generic
                let address = generic ? "172.30.255.42" : ProxyAssistantConfig.address
                copyLine(generic ? ProxyAssistantConfig.domain : ProxyAssistantConfig.rules[0], value: ProxyAssistantConfig.domain,
                         key: "domain", title: SharedCopy.t("workspace.panel.copyDomain"))
                copyLine(generic ? address : ProxyAssistantConfig.rules[1], value: address,
                         key: "address", title: generic ? SharedCopy.t("workspace.panel.copyIP") : SharedCopy.t("workspace.panel.copyRange"))
            }
            .padding(.horizontal, 8).padding(.vertical, 5)
            .background(Color.token("panelField"), in: RoundedRectangle(cornerRadius: 6))
            .overlay(RoundedRectangle(cornerRadius: 6).strokeBorder(Color(nsColor: .separatorColor), lineWidth: 0.5).allowsHitTesting(false))
        }
    }
    private func copyLine(_ line: String, value: String, key: String, title: String) -> some View {
        ProxyRuleLine(line: line, title: title, key: key, copied: copied == key) {
            Clipboard.copy(value)
            copied = key
        }
    }

    @ViewBuilder private var fileOptions: some View {
        let title: (ProxyAssistantFormat) -> String = { value in
            switch value {
            case .clashScript: SharedCopy.t("proxyAssistantMac.format.script")
            case .mihomo: SharedCopy.t("proxyAssistant.format.mihomo")
            case .singBox: SharedCopy.t("proxyAssistant.format.singbox")
            }
        }
        HStack(spacing: 7) {
            Text(SharedCopy.t("workspace.panel.format")).foregroundStyle(Color.panelMuted)
            PanelMenuButton(SharedCopy.t("workspace.panel.format"), .choice(title(model.format)),
                            options: PanelOption.choices(ProxyAssistantFormat.allCases, selected: model.format, label: title) { v in
                if model.format != v { model.invalidate(); model.format = v; copied = nil }
            })
            .fixedSize().disabled(model.selecting)
        }
        if model.format == .clashScript {
            ForEach(["proxyAssistant.script.step1", "proxyAssistant.script.step2", "proxyAssistant.script.step3"], id: \.self) { Text(SharedCopy.t($0)) }
            copyButton(SharedCopy.t("workspace.panel.copyScript"), value: ProxyAssistantConfig.script, key: "script")
            Text(SharedCopy.t("proxyAssistant.scriptFile")).panelFont(11).foregroundStyle(Color.panelMuted)
        } else {
            Text(SharedCopy.t("proxyAssistant.guide." + (model.format == .mihomo ? "mihomo" : "singbox")))
            if model.format == .mihomo {
                Text(SharedCopy.t("proxyAssistantMac.formatLimit")).panelFont(11).foregroundStyle(Color.panelMuted)
            }
        }
        if model.format != .singBox {
            DisclosureGroup(SharedCopy.t("workspace.panel.manualRules")) {
                VStack(alignment: .leading, spacing: 5) {
                    Text(SharedCopy.t("compat.rules.detail"))
                    Text(ProxyRules.rulesText).font(.system(size: 11, design: .monospaced)).textSelection(.enabled)
                    copyButton(SharedCopy.t("workspace.panel.copyRules"), value: ProxyRules.rulesText, key: "yaml")
                }.padding(.top, 6)
            }
        }
        if !model.hasBackup && !readOnly {
            Text(SharedCopy.t("proxyAssistant.backup")).panelFont(11).foregroundStyle(Color.panelMuted)
        }
        if let preview = model.preview {
            Text(SharedCopy.f("proxyAssistant.file", ["name": preview.url.lastPathComponent])).textSelection(.enabled)
            if !preview.patch.changes.isEmpty {
                Text(SharedCopy.t("proxyAssistant.preview")).fontWeight(.medium)
                ForEach(preview.patch.changes, id: \.self) { change in
                    Text(SharedCopy.t("proxyAssistant.change." + change))
                }
            }
        }
        if model.hasBackup {
            Text(SharedCopy.t("proxyAssistantMac.backupLocal")).panelFont(11).foregroundStyle(Color.panelMuted)
            HStack {
                Button(SharedCopy.t("workspace.panel.restore")) { confirmation = .restore }.accessibilityIdentifier("proxyAssistant.restore")
                Button(SharedCopy.t("proxyAssistant.discard")) { confirmation = .discard }.accessibilityIdentifier("proxyAssistant.discard")
            }.disabled(!canEdit)
        }
    }

    private var footer: some View {
        HStack(spacing: 7) {
            if runner.running {
                ProgressView().controlSize(.small)
                    .accessibilityLabel(SharedCopy.t("status.checking.headline"))
            }
            Spacer(minLength: 0)
            if model.client == .file {
                if let preview = model.preview {
                    Button(SharedCopy.t("workspace.panel.discard")) { model.invalidate() }
                    if !preview.patch.changes.isEmpty {
                        Button(SharedCopy.t("workspace.panel.apply")) {
                            cancelDiagnosis()
                            model.save()
                        }
                        .buttonStyle(PanelButtonStyle(prominent: true))
                        .disabled(!canEdit || model.hasBackup).accessibilityIdentifier("proxyAssistant.save")
                    }
                } else if !model.hasBackup {
                    Button(SharedCopy.t("workspace.panel.choose")) { cancelDiagnosis(); model.selectFile() }
                        .disabled(!canEdit).accessibilityIdentifier("proxyAssistant.select")
                }
            } else {
                Button(runner.running ? SharedCopy.t("workspace.panel.stop") : SharedCopy.t("workspace.panel.check")) {
                    if runner.running { cancelDiagnosis() } else { runDiagnosis() }
                }
                .keyboardShortcut(runner.running && !showInfo ? .cancelAction : nil)
                .disabled(!runner.running && (app.busy || app.isMaintaining))
                .help(SharedCopy.t("proxyAssistant.testDetail"))
                .accessibilityIdentifier("proxyAssistant.test")
                copyButton(SharedCopy.t("workspace.panel.copyRules"), value: rules, key: "all")
                    .accessibilityIdentifier("proxyAssistant.copyRules")
            }
            if model.preview == nil {
                Button(SharedCopy.t("action.done"), action: close)
                    .buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
            }
        }
    }

    private func copyButton(_ title: String, value: String, key: String) -> some View {
        Button {
            Clipboard.copy(value)
            copied = key
        } label: {
            PanelCopyLabel(title: title, copied: copied == key)
        }
    }

    private func select(_ client: ProxyAssistantModel.Client) {
        guard client != model.client else { return }
        model.invalidate()
        cancelDiagnosis()
        copied = nil
        confirmation = nil
        model.client = client
    }

    private func runDiagnosis() {
        guard !runner.running, !app.busy, !app.isMaintaining else { return }
        if !app.isPreview { proxy = ProxyRules.summarize(ProxySnapshot.readSystem()) }
        toolToken = app.beginCampusDirectToolCheck()
        runner.run(proxy: proxy?.state ?? app.systemProxyKey, tunnel: app.tunnelActive ? "detected" : "notDetected",
                   preview: app.isPreview, physicalCheck: app.campusDirectProbe())
    }
    private func cancelDiagnosis() {
        toolToken = nil
        runner.reset()
        app.cancelCampusDirectToolChecks()
    }
    private func close() {
        model.invalidate()
        cancelDiagnosis()
        confirmation = nil
        dismiss()
    }
}
#endif
