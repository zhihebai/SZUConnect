#if os(macOS)
import AppKit
import SwiftUI

extension AppModel: AppUninstallModel {}

/// Cancel, Escape and the close control all dismiss this confirmation without
/// invoking the service. Once confirmed, do not interrupt a partially finished cleanup.
struct AppUninstallSheet: View {
    @ObservedObject var model: AppModel
    let close: () -> Void
    @StateObject private var controller = AppUninstallController(prepareUIForMaintenance: {
        DashboardApplicationDelegate.prepareForAppMaintenance()
        await CompatibilityRunner.stopAllForAppMaintenance()
    }, finish: { DashboardApplicationDelegate.finishAppUninstall() })
    @State private var removeData = false
    @FocusState private var cancelFocused: Bool

    var body: some View {
        VStack(spacing: 12) {
            Image(nsImage: NSApp.applicationIconImage).resizable().frame(width: 52, height: 52)
                .accessibilityHidden(true)
            Text(SharedCopy.t("workspace.panel.uninstallTitle")).panelFont(13, weight: .semibold)
            Text(SharedCopy.t("uninstall.detail"))
            if !["/Applications", FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Applications").path]
                .contains(Bundle.main.bundleURL.deletingLastPathComponent().path) {
                Text(SharedCopy.t("uninstall.mac.location"))
                    .foregroundStyle(Color.panelMuted)
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("uninstall.location")
            }
            Toggle(SharedCopy.t("uninstall.removeData"), isOn: $removeData)
                .toggleStyle(PanelToggle())
                .disabled(controller.preparing || controller.running || model.isMaintaining)
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("uninstall.removeData")
            Text(SharedCopy.t(removeData ? "uninstall.mac.cleanupWarning" : "uninstall.mac.keepDetail"))
                .foregroundStyle(Color.panelMuted).fixedSize(horizontal: false, vertical: true)
            if controller.preparing || controller.running {
                ProgressView(SharedCopy.t(controller.preparing ? "uninstall.mac.preparing" : "uninstall.working"))
                    .controlSize(.small).accessibilityIdentifier("uninstall.progress")
            }
            if let message = controller.errorMessage {
                Text(message).fixedSize(horizontal: false, vertical: true).accessibilityIdentifier("uninstall.error")
            }
            if let report = controller.report {
                Grid(alignment: .leading, horizontalSpacing: 14, verticalSpacing: 4) {
                    ForEach(AppUninstallStep.allCases, id: \.rawValue) { step in
                        GridRow {
                            Text(SharedCopy.t("uninstall.mac.step." + step.rawValue))
                            Text(stepStatus(report.steps[step] ?? .pending)).foregroundStyle(Color.panelMuted)
                        }
                    }
                }.accessibilityIdentifier("uninstall.results")
            }
            if model.isMaintaining && !controller.running {
                Text(SharedCopy.t("uninstall.mac.paused")).fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 9) {
                Button(action: cancel) { Text(SharedCopy.t("action.cancel")).frame(maxWidth: .infinity) }
                    .keyboardShortcut(.cancelAction).focused($cancelFocused)
                    .disabled(controller.running).accessibilityIdentifier("uninstall.cancel")
                Button(role: .destructive) {
                    Task { await controller.confirm(model: model, removeData: removeData) }
                } label: {
                    Text(SharedCopy.t(controller.report == nil ? "uninstall.confirm" : "action.retry"))
                        .frame(maxWidth: .infinity)
                }
                .disabled(controller.preparing || controller.running || !model.canUninstallApplication)
                .accessibilityIdentifier("uninstall.confirm")
            }.buttonStyle(PanelButtonStyle(large: true))
        }
        .multilineTextAlignment(.center)
        .panelFont()
        .padding(20).frame(width: 330).foregroundStyle(Color.panelInk).background(Color.token("panelSolid"))
        .overlay(alignment: .topTrailing) {
            SmallSymbol(symbol: .close, title: SharedCopy.t("action.close"), size: 11, action: cancel)
                .padding(8).disabled(controller.running)
                .accessibilityIdentifier("uninstall.close")
        }
        .interactiveDismissDisabled(controller.running)
        .defaultFocus($cancelFocused, true)
        .onAppear {
            if model.isMaintaining { removeData = model.uninstallRemovesData }
            controller.configure(model: model)
        }
        .onDisappear { controller.cancelPreparation() }
    }

    private func cancel() {
        guard !controller.running else { return }
        controller.cancelPreparation()
        close()
    }

    private func stepStatus(_ status: AppUninstallStepState) -> String {
        let key: String
        switch status {
        case .completed: key = "completed"
        case .notRequested: key = "notRequested"
        case .pending: key = "pending"
        case .failed: key = "failed"
        }
        return SharedCopy.t("uninstall.mac.status." + key)
    }
}
#endif
