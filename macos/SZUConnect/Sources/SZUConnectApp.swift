import SwiftUI
#if os(macOS)
import AppKit
import Combine
import Carbon
#endif

@main struct SZUConnectApp: App {
    @StateObject private var model: AppModel
    #if os(macOS)
    @NSApplicationDelegateAdaptor(DashboardApplicationDelegate.self) private var appDelegate
    // Acquire before constructing AppModel, including --observe-only launches.
    private let instanceLock: SingleInstanceLock
    #else
    @Environment(\.scenePhase) private var phase
    #endif

    init() {
        #if os(macOS)
        AppStartupSignals.configure()
        instanceLock = Self.acquireInstanceOrExit()
        #endif
        let initialModel = AppModel()
        _model = StateObject(wrappedValue: initialModel)
        #if os(macOS)
        DashboardApplicationDelegate.prepare(model: initialModel)
        #endif
    }

    #if os(macOS)
    private static func acquireInstanceOrExit() -> SingleInstanceLock {
        guard let identifier = Bundle.main.bundleIdentifier,
              let cache = FileManager.default.urls(for: .cachesDirectory, in: .userDomainMask).first else {
            startupFailure()
        }
        let preview = AppBuildInfo.offlinePreview
        do {
            if let lock = try SingleInstanceLock.acquire(bundleIdentifier: identifier, cacheDirectory: cache, preview: preview) {
                if preview { return lock }
                // Older releases do not own this lock. Reuse an already launched copy before
                // initializing a second model; newly starting peers are coordinated by flock.
                if let existing = runningPeer(identifier: identifier, cache: cache, preview: false), existing.isFinishedLaunching {
                    activateAndExit(existing)
                }
                return lock
            }
        } catch { startupFailure() }
        guard let existing = runningPeer(identifier: identifier, cache: cache, preview: preview) else {
            startupFailure(SharedCopy.t("error.startupBusy"))
        }
        activateAndExit(existing)
    }

    private static func runningPeer(identifier: String, cache: URL, preview: Bool) -> NSRunningApplication? {
        let peers = NSRunningApplication.runningApplications(withBundleIdentifier: identifier)
            .filter { $0.processIdentifier != ProcessInfo.processInfo.processIdentifier && !$0.isTerminated }
        guard !peers.isEmpty else { return nil }
        // Launch Services may list the preview and the live application under the same ID.
        // A preview must never reopen a normal session or block a normal launch.
        let owner = SingleInstanceLock.previewOwner(bundleIdentifier: identifier, cacheDirectory: cache)
        return peers.filter { ($0.processIdentifier == owner) == preview }
            .min { ($0.launchDate ?? .distantFuture) < ($1.launchDate ?? .distantFuture) }
    }

    static let previewReopen = Notification.Name("local.SZUConnect.offlinePreview.reopen")

    private static func activateAndExit(_ existing: NSRunningApplication) -> Never {
        existing.activate(options: [.activateAllWindows])
        if AppBuildInfo.offlinePreview {
            // Opening the URL again without the preview flag can launch the real app.
            DistributedNotificationCenter.default().postNotificationName(previewReopen,
                object: String(existing.processIdentifier), userInfo: nil, deliverImmediately: true)
            exit(0)
        }
        if let url = existing.bundleURL {
            let configuration = NSWorkspace.OpenConfiguration()
            configuration.activates = true
            configuration.createsNewApplicationInstance = false
            NSWorkspace.shared.openApplication(at: url, configuration: configuration) { _, _ in exit(0) }
            // Give Launch Services time to send reopen when the dashboard was closed.
            DispatchQueue.main.asyncAfter(deadline: .now() + 3) { exit(0) }
            RunLoop.main.run()
        }
        exit(0)
    }

    private static func startupFailure(_ message: String = SharedCopy.t("error.startupUnavailable")) -> Never {
        let policyAccepted = NSApplication.shared.setActivationPolicy(.regular)
        NSApplication.shared.activate(ignoringOtherApps: true)
        let alert = NSAlert()
        alert.messageText = SharedCopy.t("error.startupTitle")
        alert.informativeText = message
        alert.addButton(withTitle: SharedCopy.t("tray.quit"))
        if !policyAccepted { alert.window.level = .floating }
        alert.runModal()
        exit(1)
    }
    #endif

    var body: some Scene {
        #if os(macOS)
        Settings { EmptyView() }
            .commands { PanelCommands() }
        #else
        WindowGroup(SharedCopy.t("app.name"), id: "dashboard") {
            ContentView().environmentObject(model)
                .onChange(of: phase, initial: true) { _, value in model.setForeground(value == .active) }
        }
        #endif
    }
}

#if os(macOS)
@MainActor
final class DashboardApplicationDelegate: NSObject, NSApplicationDelegate {
    private static weak var current: DashboardApplicationDelegate?
    private static var preparedModel: AppModel?
    private let uninstallLifecycle = AppUninstallLifecycle()
    private var controller: PanelController?
    static var panel: PanelController? { current?.controller }
    private var model: AppModel? { controller?.session.model }
    private var finishedLaunching = false
    private var startupHandled = false
    private var backgroundLaunch = false

    override init() {
        super.init()
        Self.current = self
    }

    static func prepare(model: AppModel) { preparedModel = model }

    private func configure() {
        guard let value = Self.preparedModel, model !== value else { return }
        controller = PanelController(model: value)
        Self.preparedModel = nil
    }

    private func completeStartup() {
        guard finishedLaunching, !startupHandled, let controller else { return }
        startupHandled = true
        controller.start(background: backgroundLaunch)
    }

    static func showDashboard() { panel?.present() }
    func applicationShouldTerminateAfterLastWindowClosed(_ sender: NSApplication) -> Bool { false }

    func applicationShouldTerminate(_ sender: NSApplication) -> NSApplication.TerminateReply {
        if uninstallLifecycle.isFinishing {
            return uninstallLifecycle.terminationRequested ? .terminateNow : .terminateCancel
        }
        return controller?.terminationReply(sender) ?? .terminateNow
    }

    func applicationWillTerminate(_ notification: Notification) {
        if AppBuildInfo.offlinePreview { DistributedNotificationCenter.default().removeObserver(self) }
        controller?.shutdown()
    }

    static func finishAppUninstall() {
        guard let current, current.model?.isMaintaining == true else { return }
        current.uninstallLifecycle.finish()
    }

    static func prepareForAppMaintenance() { panel?.prepareForMaintenance() }

    func applicationWillFinishLaunching(_ notification: Notification) { configure() }
    func applicationDidBecomeActive(_ notification: Notification) { model?.setForeground(true) }

    func applicationDidFinishLaunching(_ notification: Notification) {
        NSWindow.allowsAutomaticWindowTabbing = false
        if AppBuildInfo.offlinePreview {
            DistributedNotificationCenter.default().addObserver(self, selector: #selector(reopenPreview),
                name: SZUConnectApp.previewReopen, object: String(ProcessInfo.processInfo.processIdentifier))
        }
        let event = NSAppleEventManager.shared().currentAppleEvent
        let loginEvent = event?.paramDescriptor(forKeyword: keyAEPropData)?.enumCodeValue == keyAELaunchedAsLogInItem
            || event?.paramDescriptor(forKeyword: keyAELaunchedAsLogInItem) != nil
        let isolatedBackground = model?.isPreview == true
            && Bundle.main.object(forInfoDictionaryKey: "SZUPreviewBackgroundLaunch") as? Bool == true
        backgroundLaunch = loginEvent || isolatedBackground
        finishedLaunching = true
        configure()
        completeStartup()
    }

    @objc private func reopenPreview(_ notification: Notification) {
        if model?.isPreview == true { Self.showDashboard() }
    }

    func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
        Self.showDashboard()
        return false
    }
}


struct PanelCommands: Commands {
    @MainActor private func run(_ item: PanelCommand) { DashboardApplicationDelegate.panel?.perform(item) }

    var body: some Commands {
        CommandGroup(replacing: .newItem) {}
        CommandGroup(replacing: .appSettings) {
            Button(SharedCopy.t("workspace.routeSetting")) { run(.preferences) }.keyboardShortcut(",")
        }
        CommandGroup(replacing: .appInfo) {
            Button(SharedCopy.t("about.title")) { run(.about) }
            Button(SharedCopy.t("workspace.updates.menu")) { run(.updates) }
                .disabled(DashboardApplicationDelegate.panel?.session.updates.permitted == false)
        }
        CommandGroup(replacing: .appTermination) {
            Button(SharedCopy.t("action.quit")) { run(.quit) }.keyboardShortcut("q")
        }
        CommandMenu(SharedCopy.t("workspace.panel.network")) {
            Button(SharedCopy.t("workspace.panel.check")) { run(.check) }.keyboardShortcut("r")
            Button(SharedCopy.t("probe.complete.title")) { run(.full) }.keyboardShortcut("r", modifiers: [.option, .command])
            Button(SharedCopy.t("action.login")) { run(.login) }.keyboardShortcut("l")
            Divider()
            Button(SharedCopy.t("workspace.panel.history")) { run(.history) }.keyboardShortcut("y")
            Button(SharedCopy.t("connection.tile.network")) { run(.details) }.keyboardShortcut("i")
            Button(SharedCopy.t("workspace.panel.search")) { run(.search) }.keyboardShortcut("f")
        }
        CommandGroup(before: .windowArrangement) {
            Button(SharedCopy.t("workspace.panel.show")) { run(.show) }.keyboardShortcut("0")
        }
        CommandGroup(replacing: .help) {
            Button(SharedCopy.t("action.help")) { run(.help) }.keyboardShortcut("?", modifiers: .command)
        }
    }
}
#endif
