#if os(macOS)
import AppKit
import CoreServices

// Finder replacement and in-app exchange both start a new copy at the old path.
enum InstalledAppIcon {
    private static let registrationKey = "registeredAppIcon"

    @MainActor static func refresh(defaults: UserDefaults?, bundle: Bundle = .main) {
        guard let defaults, let name = bundle.object(forInfoDictionaryKey: "CFBundleIconName") as? String,
              let icon = bundle.image(forResource: NSImage.Name(name)), icon.isValid else { return }
        NSApp.applicationIconImage = icon

        let app = bundle.bundleURL.standardizedFileURL
        let userApps = FileManager.default.homeDirectoryForCurrentUser.appendingPathComponent("Applications")
        guard ["/Applications", userApps.path].contains(app.deletingLastPathComponent().path),
              app.resolvingSymlinksInPath().path == app.path else { return }
        let build = bundle.object(forInfoDictionaryKey: "CFBundleVersion") as? String ?? ""
        Task.detached(priority: .utility) {
            registerIfNeeded(app, icon: name, build: build, defaults: defaults)
        }
    }

    static func registerIfNeeded(_ app: URL, icon: String, build: String, defaults: UserDefaults,
                                 register: (URL) -> Bool = { LSRegisterURL($0 as CFURL, true) == noErr }) {
        func identity() -> String? {
            var file = stat()
            guard lstat(app.path, &file) == 0, file.st_mode & S_IFMT == S_IFDIR else { return nil }
            return "\(icon):\(build):\(file.st_dev):\(file.st_ino)"
        }
        guard let key = identity(), defaults.string(forKey: registrationKey) != key,
              register(app), identity() == key else { return }
        defaults.set(key, forKey: registrationKey)
    }
}

/// Window ownership is separate from visibility: minimizing or hiding an app does not close it.
struct DockWindowState: Equatable {
    var isOpen: Bool
    var isVisible: Bool
    var isMiniaturized: Bool
    var appIsHidden: Bool

    var hasSheet = false

    var needsDock: Bool { isOpen && (isVisible || isMiniaturized || appIsHidden || hasSheet) }
}

enum DockVisibilityDecision {
    static func policy(alwaysShow: Bool, windows: [DockWindowState], interacting: Bool) -> NSApplication.ActivationPolicy {
        alwaysShow || interacting || windows.contains(where: \.needsDock) ? .regular : .accessory
    }
}

/// Owns activation policy only. Background network and model updates never activate a window.
@MainActor
final class DockVisibilityController {
    private final class TrackedWindow {
        weak var window: NSWindow?
        var open = true
        var lastState: DockWindowState?
        init(_ window: NSWindow) { self.window = window }
    }

    private let application: NSApplication
    private var tracked: [ObjectIdentifier: TrackedWindow] = [:]
    private var observers: [NSObjectProtocol] = []
    private var permissionOwners = Set<ObjectIdentifier>()
    private var modalActive = false
    private var scheduled = false
    private var started = false
    private var startupSettled = false
    private var presentingUserWindow = false
    private(set) var alwaysShow = false
    var onFailure: (() -> Void)?

    init(application: NSApplication? = nil) {
        self.application = application ?? .shared
    }

    func start(alwaysShow: Bool) {
        self.alwaysShow = alwaysShow
        guard !started else { synchronize(); return }
        started = true
        let center = NotificationCenter.default
        for name in [NSWindow.didBecomeKeyNotification, NSWindow.didBecomeMainNotification,
                     NSWindow.didMiniaturizeNotification, NSWindow.didDeminiaturizeNotification,
                     NSWindow.willBeginSheetNotification, NSWindow.didEndSheetNotification,
                     NSWindow.didUpdateNotification] {
            observers.append(center.addObserver(forName: name, object: nil, queue: .main) { [weak self] note in
                MainActor.assumeIsolated {
                    guard let self else { return }
                    if note.name == NSWindow.didUpdateNotification {
                        guard let window = note.object as? NSWindow, self.updateNeedsSync(window) else { return }
                    } else if let window = note.object as? NSWindow, self.isUserWindow(window),
                              window.isVisible || window.isMiniaturized {
                        let visibleReopen = note.name == NSWindow.didBecomeKeyNotification
                            || note.name == NSWindow.didBecomeMainNotification
                            || note.name == NSWindow.didDeminiaturizeNotification
                        if self.item(for: window) == nil || visibleReopen { self.track(window) }
                    }
                    self.scheduleSynchronization()
                }
            })
        }
        observers.append(center.addObserver(forName: NSWindow.willCloseNotification, object: nil, queue: .main) { [weak self] note in
            MainActor.assumeIsolated {
                guard let self, let window = note.object as? NSWindow else { return }
                self.item(for: window)?.open = false
                if self.isUserWindow(window) { self.presentingUserWindow = false }
                self.scheduleSynchronization()
            }
        })
        for name in [NSApplication.didHideNotification, NSApplication.didUnhideNotification,
                     NSApplication.didBecomeActiveNotification, NSApplication.didResignActiveNotification] {
            observers.append(center.addObserver(forName: name, object: application, queue: .main) { [weak self] _ in
                MainActor.assumeIsolated { self?.scheduleSynchronization() }
            })
        }
        observers.append(center.addObserver(forName: Notification.Name("SZUConnect.permissionInteraction"), object: nil, queue: .main) { [weak self] note in
            MainActor.assumeIsolated {
                guard let self, let owner = note.object as AnyObject?, let active = note.userInfo?["active"] as? Bool else { return }
                let id = ObjectIdentifier(owner)
                if active { self.permissionOwners.insert(id) } else { self.permissionOwners.remove(id) }
                self.scheduleSynchronization()
            }
        })
        synchronize()
    }

    func setAlwaysShow(_ enabled: Bool) {
        guard alwaysShow != enabled else { return }
        alwaysShow = enabled
        synchronize()
    }

    func finishStartup() {
        startupSettled = true
        synchronize()
    }

    private func item(for window: NSWindow) -> TrackedWindow? {
        guard let item = tracked[ObjectIdentifier(window)], item.window === window else { return nil }
        return item
    }

    func track(_ window: NSWindow) {
        if let prior = item(for: window) {
            prior.open = true
            return
        }
        tracked[ObjectIdentifier(window)] = TrackedWindow(window)
    }

    private func state(_ window: NSWindow, open: Bool) -> DockWindowState {
        DockWindowState(isOpen: open, isVisible: window.isVisible, isMiniaturized: window.isMiniaturized,
                        appIsHidden: application.isHidden, hasSheet: window.attachedSheet != nil)
    }

    // Scrolling and typing can each trigger didUpdate. A full scan is only
    // needed after an actual window transition or a change in modal state.
    private func updateNeedsSync(_ window: NSWindow) -> Bool {
        let modalChanged = modalActive != (application.modalWindow != nil)
        guard let value = item(for: window) else {
            return modalChanged || ((window.isVisible || window.isMiniaturized) && isUserWindow(window))
        }
        let current = state(window, open: value.open)
        return modalChanged || value.lastState != current
            || (presentingUserWindow && value.open && current.isVisible)
    }

    /// Explicit user actions may reveal a window; routine state refreshes cannot call this.
    func prepareToPresent(_ window: NSWindow? = nil) {
        presentingUserWindow = true
        if let window { track(window) }
        apply(.regular)
    }

    func scheduleSynchronization() {
        guard !scheduled else { return }
        scheduled = true
        DispatchQueue.main.async { [weak self] in
            guard let self else { return }
            self.scheduled = false
            self.synchronize()
        }
    }

    func synchronize() {
        guard started, startupSettled else { return }
        tracked = tracked.filter { $0.value.window != nil }
        // Retain auxiliary dialogs, but exclude status-item panels and AppKit's menu windows.
        for window in application.windows where isUserWindow(window) && window.isVisible {
            if item(for: window) == nil { track(window) }
        }
        modalActive = application.modalWindow != nil
        let windows = tracked.values.compactMap { item -> DockWindowState? in
            guard let window = item.window else { return nil }
            let current = state(window, open: item.open)
            item.lastState = current
            if presentingUserWindow, item.open, current.isVisible, isUserWindow(window) { presentingUserWindow = false }
            return current
        }
        apply(DockVisibilityDecision.policy(alwaysShow: alwaysShow, windows: windows,
              interacting: modalActive || !permissionOwners.isEmpty || presentingUserWindow))
    }

    private func isUserWindow(_ window: NSWindow) -> Bool {
        if window.identifier?.rawValue == "SZUConnect.dashboard" { return true }
        let className = NSStringFromClass(type(of: window))
        return window.canBecomeKey && window.level.rawValue < NSWindow.Level.statusBar.rawValue
            && !window.styleMask.contains(.nonactivatingPanel)
            && !className.contains("MenuBarExtra") && !className.contains("NSStatusBar")
            && !className.contains("NSMenu")
    }

    private func apply(_ desired: NSApplication.ActivationPolicy) {
        guard application.activationPolicy() != desired else { return }
        let accepted = application.setActivationPolicy(desired)
        guard accepted, application.activationPolicy() == desired else {
            // Keep the current policy and the independent menu-bar entry available.
            onFailure?()
            return
        }
    }

    deinit {
        for observer in observers { NotificationCenter.default.removeObserver(observer) }
    }
}
#endif
