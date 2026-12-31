#if os(macOS)
import SwiftUI
import AppKit
import Combine
import QuartzCore

enum PanelCommand: Int, CaseIterable {
    case show, check, full, login, history, details, search, preferences, help, about, quit, updates

    var key: String {
        switch self {
        case .show: "0"
        case .check, .full: "r"
        case .login: "l"
        case .history: "y"
        case .details: "i"
        case .search: "f"
        case .preferences: ","
        case .help: "?"
        case .quit: "q"
        case .about, .updates: ""
        }
    }
}

final class ConnectionPanel: NSPanel {
    override var canBecomeKey: Bool { true }
    var pinned = true
    var inTransit = false
    var pulling = false
    var onCloseRequest: (() -> Void)?
    var acceptsPointer: (() -> Bool)?
    override var canBecomeMain: Bool { !pinned }
    override func constrainFrameRect(_ frameRect: NSRect, to screen: NSScreen?) -> NSRect {
        // Allow a titlebar to emerge above the pointer without pushing the
        // contents down when the window is still near the menu bar.
        if pulling || inTransit { return frameRect }
        return super.constrainFrameRect(frameRect, to: screen)
    }
    func setPinned(_ pinned: Bool) {
        self.pinned = pinned
        isMovable = !pinned
        isExcludedFromWindowsMenu = pinned
        for type: NSWindow.ButtonType in [.closeButton, .miniaturizeButton, .zoomButton] {
            standardWindowButton(type)?.isHidden = pinned
        }
    }
    override func sendEvent(_ event: NSEvent) {
        if canBecomeMain, event.type == .leftMouseDown, !NSApp.isActive { NSApp.activate() }
        // The layer moves inside a full-size window. Ignore presses on the
        // invisible destination and never end a reveal on momentum scrolling.
        if pinned, [.leftMouseDown, .rightMouseDown, .otherMouseDown, .scrollWheel].contains(event.type),
           acceptsPointer?() == false { return }
        super.sendEvent(event)
    }
    override func cancelOperation(_ sender: Any?) { performClose(sender) }
    override func performClose(_ sender: Any?) {
        guard attachedSheet == nil else { return }
        if pinned, let onCloseRequest { onCloseRequest() }
        else if delegate?.windowShouldClose?(self) ?? true { close() }
    }
}

@MainActor
final class PanelController: NSObject, NSWindowDelegate {
    let session: PanelSession
    private var model: AppModel { session.model }
    private let dock = DockVisibilityController()
    private var subscriptions: Set<AnyCancellable> = []
    private var monitor: Any?
    private var outside: Any?
    private var updating = false
    private var listening = false
    private var awaitingPath = false
    private var alertOpen = false
    private weak var cancelButton: NSButton?
    private var menuOpen = false
    private var tip: NSPopover?
    private var statusItem: NSStatusItem?
    private var cachedSymbol: LinkPresentation.Symbol?
    private var expiry: Timer?
    private var expiresAt: Date?
    private var anchor: NSPoint?
    private var sizingWithPointer = false
    private var resizing = false
    private var resizeStart: (height: CGFloat, list: CGFloat)?
    private var measured: CGFloat = 0
    private var savedWidth: CGFloat = 300
    private(set) var window: NSWindow?
    private(set) var utilities: [PanelUtility: NSWindow] = [:]
    private var motion: PanelWindowMotion?
    private var flight: StatusPanelMotion?
    private var utilityMotion: [PanelUtility: PanelWindowMotion] = [:]
    private var utilitySizes: [PanelUtility: NSSize] = [:]
    private var drag: PanelPull?
    private let wave = PanelFrameClock()
    private var waveShape = PanelWave.Shape.resting
    static let waveFrames = (0...PanelWave.halfCycle).map { icon(.active, shape: PanelWave.shape($0)) }
    private lazy var notices = PanelNotifications(session)
    private var showing: Bool {
        guard let window else { return false }
        return window.isVisible && !window.isMiniaturized && !NSApp.isHidden && flight?.closing != true
    }
    private var allowed: Bool {
        !model.isMaintaining && !alertOpen && NSApp.modalWindow == nil
            && NSApp.keyWindow?.sheetParent == nil && NSApp.keyWindow?.attachedSheet == nil
    }

    init(model: AppModel) {
        session = PanelSession(model)
        super.init()
        session.owner = self
    }

    func start(background: Bool) {
        guard !listening else { return }
        listening = true
        session.updates.onReleaseChange = { [weak self] in self?.scheduleUpdate() }
        session.updates.onNoticeChange = { [weak self] version in
            self?.notices.updateAvailable(version)
        }
        session.updates.start()
        model.$isOnline.removeDuplicates().dropFirst().filter { $0 }
            .debounce(for: .seconds(2), scheduler: DispatchQueue.main)
            .sink { [weak self] _ in self?.session.updates.checkIfDue() }.store(in: &subscriptions)
        InstalledAppIcon.refresh(defaults: model.userInterfaceDefaults)
        dock.onFailure = { [weak self] in self?.model.reportDockVisibilityFailure() }
        dock.start(alwaysShow: model.alwaysShowDockIcon)
        let status = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        statusItem = status
        if let button = status.button {
            button.target = self
            button.action = #selector(pressed(_:))
            button.sendAction(on: [.leftMouseUp, .rightMouseUp])
            button.setAccessibilityLabel(SharedCopy.t("app.name"))
        }
        model.$alwaysShowDockIcon.removeDuplicates().sink { [weak self] in self?.dock.setAlwaysShow($0) }.store(in: &subscriptions)
        for changes in [model.objectWillChange, model.wifiRecovery.objectWillChange, session.objectWillChange] {
            changes.sink { [weak self] _ in self?.scheduleUpdate() }.store(in: &subscriptions)
        }
        session.report.$state.removeDuplicates().sink { [weak self] state in
            guard let self, !self.model.isMaintaining else { return }
            switch state {
            case .saved: self.session.say(SharedCopy.t("workspace.panel.exported"))
            case .cancelled: self.session.say(SharedCopy.t("workspace.panel.cancelledExport"))
            case .failed: self.model.errorMessage = SharedCopy.t("workspace.panel.exportFailed")
            default: break
            }
        }.store(in: &subscriptions)
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.keyDown, .leftMouseDown, .leftMouseDragged, .leftMouseUp, .rightMouseDown]) { [weak self] event in
            let handled = MainActor.assumeIsolated { self?.handle(event) == true }
            return handled ? nil : event
        }
        NotificationCenter.default.publisher(for: NSApplication.didChangeScreenParametersNotification)
            .receive(on: RunLoop.main)
            .sink { [weak self] _ in
                self?.realignOnScreen()
            }.store(in: &subscriptions)
        NSWorkspace.shared.notificationCenter.publisher(for: NSWorkspace.accessibilityDisplayOptionsDidChangeNotification)
            .receive(on: RunLoop.main)
            .sink { [weak self] _ in
                if PanelWindowMotion.reduced { self?.flight?.settle() }
                self?.updateIndicator(force: true)
            }
            .store(in: &subscriptions)
        if session.allowsNotifications { notices.attach() }
        update()
        dock.finishStartup()
        if !background { presentAfterStatusLayout() }
    }

    /// At launch AppKit can return a placeholder window at the bottom-left until
    /// the menu extras have their first layout. Wait for its anchor before showing.
    private func presentAfterStatusLayout(attempt: Int = 0) {
        guard listening, window == nil, utilities.isEmpty else { return }
        if statusAnchor != nil || attempt >= 12 {
            if WalkStop.firstLaunch(defaults: model.userInterfaceDefaults,
                                    returning: model.legacyUserAtLaunch || model.hasSavedCredentials),
               !model.hasModalError && !model.isPreview {
                session.walkthrough.start(initial: true)
            } else { present() }
            return
        }
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.04) { [weak self] in
            self?.presentAfterStatusLayout(attempt: attempt + 1)
        }
    }

    private func scheduleUpdate() {
        guard listening, !updating else { return }
        updating = true
        DispatchQueue.main.async { [weak self] in
            self?.updating = false
            self?.update()
        }
    }

    var walkIcon: NSRect? { statusRect }
    var walkScreen: NSScreen? { statusItem?.button?.window?.screen }
    var walkAppearance: NSAppearance? { currentAppearance }
    func hideForWalkthrough() {
        guard !session.detached else { return }
        closeIfTransient()
        flight?.settle()
    }

    private var currentAppearance: NSAppearance? {
        switch session.appearance {
        case .system: nil
        case .light: NSAppearance(named: .aqua)
        case .dark: NSAppearance(named: .darkAqua)
        }
    }

    private func update() {
        guard listening, !model.isMaintaining else { return }
        if awaitingPath, session.visible, model.hasNetworkObservation {
            awaitingPath = false
            if !model.isPreview { _ = model.refreshOnPanelOpen() }
        }
        session.maybeOfferAccount()
        if session.walkthrough.active { session.walkthrough.invalidatePosition() }
        let reading = session.reading
        updateIndicator(reading)
        var title = SharedCopy.t("app.name") + "，" + reading.title
        if let release = session.updates.release {
            title += "\n" + SharedCopy.f("workspace.updates.found", ["version": release.version.text])
        }
        if statusItem?.button?.toolTip != title {
            statusItem?.button?.toolTip = title
            statusItem?.button?.setAccessibilityLabel(title)
        }
        updateExpiry(reading)
        let appearance = currentAppearance
        for win in utilities.values where win.appearance !== appearance { win.appearance = appearance }
        if window?.appearance !== appearance { window?.appearance = appearance }
        let open = showing || utilities.values.contains { $0.isVisible && !$0.isMiniaturized }
        if session.allowsNotifications { notices.observe(reading, visible: open) }
        if open && !menuOpen && !PanelChoiceMenu.tracking && allowed && model.hasModalError { presentError() }
    }

    // A stale result must expire even when the monitor is off. No periodic UI timer.
    private func updateExpiry(_ reading: LinkPresentation) {
        let date = reading.showsResult ? reading.time?.addingTimeInterval(ConnectivityPresentation.lifetime) : nil
        guard expiresAt != date else { return }
        expiry?.invalidate()
        expiresAt = date
        guard let date, !model.isPreview else { return }
        let delay = date.timeIntervalSince(model.presentationDate)
        let timer = Timer(timeInterval: max(0, delay) + 0.05, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated {
                guard let self, self.expiresAt == date else { return }
                self.expiresAt = nil
                self.session.objectWillChange.send()
            }
        }
        expiry = timer
        RunLoop.main.add(timer, forMode: .common)
    }

    private func updateIndicator(_ reading: LinkPresentation? = nil, force: Bool = false) {
        let symbol = (reading ?? session.reading).symbol
        guard flight == nil, let button = statusItem?.button, force || cachedSymbol != symbol else { return }
        wave.stop()
        let previous = cachedSymbol
        cachedSymbol = symbol
        guard !PanelWindowMotion.reduced, let window = button.window else {
            waveShape = .resting
            button.image = Self.icon(symbol)
            return
        }
        if previous == .active && symbol == .connected && waveShape != .resting {
            let from = waveShape
            var elapsed = 0.0
            wave.start(in: window) { [weak self, weak button] _, dt in
                guard let self, let button, button.window != nil else { return false }
                elapsed += dt
                self.waveShape = from.settling(elapsed)
                let done = self.waveShape == .resting
                button.image = Self.icon(done ? .connected : .active, shape: self.waveShape)
                return !done
            }
            return
        }
        guard symbol == .active else {
            waveShape = .resting
            button.image = Self.icon(symbol)
            return
        }
        let origin = waveShape
        button.image = Self.icon(.active, shape: origin)
        let start = CACurrentMediaTime()
        wave.start(in: window) { [weak self, weak button] t, _ in
            guard let self, let button, button.window != nil else { return false }
            let elapsed = max(0, t - start)
            // Keep the first crest visible while the wave rises, then join
            // the cached cycle. Don't restart from a peak on interruption.
            let index = PanelWave.index(at: max(0, elapsed - PanelWave.riseDuration))
            let target = PanelWave.shape(index)
            let shape = target.starting(from: origin, elapsed: elapsed)
            if self.waveShape != shape {
                self.waveShape = shape
                button.image = shape == target ? Self.waveFrames[index] : Self.icon(.active, shape: shape)
            }
            return true
        }
    }

    static func icon(_ symbol: LinkPresentation.Symbol, shape: PanelWave.Shape = PanelWave.shape(0)) -> NSImage {
        StatusMark(symbol: symbol, shape: shape).image
    }

    private var currentMark: StatusMark {
        let symbol = session.reading.symbol
        let settling = symbol == .connected && waveShape != .resting
        return StatusMark(symbol: settling ? .active : symbol, shape: waveShape)
    }

    @objc private func pressed(_ sender: NSStatusBarButton) {
        guard allowed else { return }
        tip?.close()
        if let event = NSApp.currentEvent, event.type == .rightMouseUp || event.modifierFlags.contains(.control) {
            popMenu(at: NSPoint(x: 0, y: sender.bounds.maxY), in: sender, status: true)
        } else if showing && !session.detached {
            closeIfTransient()
        } else {
            present()
        }
    }

    private var statusRect: NSRect? {
        guard let button = statusItem?.button, let win = button.window,
              let screen = win.screen, statusItem?.isVisible == true else { return nil }
        let rect = win.convertToScreen(button.convert(button.bounds, to: nil))
        guard rect.width > 0, screen.frame.contains(NSPoint(x: rect.midX, y: rect.midY)),
              rect.maxY >= screen.frame.maxY - max(screen.safeAreaInsets.top, 44) else { return nil }
        return rect
    }
    private var statusAnchor: NSPoint? {
        guard let rect = statusRect else { return nil }
        return NSPoint(x: rect.midX - DashboardLayout.defaultWindowSize.width / 2, y: rect.minY - 8)
    }

    private func unfold(_ win: NSWindow) {
        win.ignoresMouseEvents = false
        guard let button = statusItem?.button, let rect = statusRect else {
            restoreIndicator()
            (win.contentView as? StatusPanelSurface)?.apply(.open, fromLeft: win.frame.width / 2)
            win.alphaValue = 1
            return
        }
        let point = NSPoint(x: rect.midX, y: rect.midY)
        if flight == nil { flight = StatusPanelMotion(panel: win, button: button, point: point) }
        wave.stop()
        flight?.move(opening: true, point: point, mark: currentMark) {}
    }

    private func restoreIndicator() {
        guard let flight else { return }
        flight.cancel()
        self.flight = nil
        updateIndicator(force: true)
    }

    func present(refresh: Bool = true) {
        guard allowed else { return }
        if session.walkthrough.step == .menu { session.walkthrough.navigate(1); return }
        if let window {
            if flight?.closing == true {
                window.makeKeyAndOrderFront(nil)
                unfold(window)
                // Preserve the pending first observation without requesting
                // another check for a panel that was already up to date.
                activate(refresh: refresh && awaitingPath)
                return
            }
            if session.detached { bringForward(window) }
            else { window.makeKeyAndOrderFront(nil) }
            activate(refresh: refresh)
            return
        }
        let status = statusAnchor
        let frame = NSScreen.main?.visibleFrame ?? .zero
        let fallback = NSPoint(x: frame.midX - savedWidth / 2, y: frame.midY + 110)
        createWindow(detached: status == nil, at: status ?? fallback, refresh: refresh)
    }

    private func activate(refresh: Bool = true) {
        tip?.close()
        model.setForeground(true)
        awaitingPath = refresh && !model.hasNetworkObservation
        session.appear(refresh: refresh)
        scheduleUpdate()
    }

    private func bringForward(_ window: NSWindow) {
        dock.prepareToPresent(window)
        NSApp.unhide(nil)
        if window.isMiniaturized { window.deminiaturize(nil) }
        NSApp.activate(ignoringOtherApps: true)
        window.makeKeyAndOrderFront(nil)
    }

    private func configureDetached(_ win: NSWindow) {
        win.titleVisibility = .hidden
        win.titlebarAppearsTransparent = true
        win.titlebarSeparatorStyle = .none
        win.identifier = NSUserInterfaceItemIdentifier("SZUConnect.dashboard")
        win.minSize = NSSize(width: 300, height: 132)
        win.collectionBehavior = [.fullScreenNone]
        win.tabbingMode = .disallowed
        win.isMovableByWindowBackground = false
    }

    func createWindow(detached: Bool, at point: NSPoint, refresh: Bool = true) {
        guard window == nil, !model.isMaintaining else { return }
        let base = DashboardLayout.defaultWindowSize
        // The unclamped left edge can fall on the display next to the menu item.
        let preferred = detached ? nil : statusItem?.button?.window?.screen
        let screen = preferred ?? NSScreen.screens.first(where: { $0.frame.contains(point) }) ?? NSScreen.main
        let visible = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1024, height: 768)
        session.displayHeight = visible.height
        let frame = DashboardLayout.fit(width: detached ? savedWidth : base.width,
                        height: base.height, top: point, visible: visible)
        let win: NSWindow
        if detached {
            win = NSWindow(contentRect: frame, styleMask: [.titled, .closable, .miniaturizable, .resizable, .fullSizeContentView],
                           backing: .buffered, defer: false)
            configureDetached(win)
        } else {
            // Prepare the native titlebar once. Replacing the style mask during
            // a drag rebuilds the frame view and can drop a display frame.
            let panel = ConnectionPanel(contentRect: frame, styleMask: [.nonactivatingPanel, .titled, .closable,
                                    .miniaturizable, .resizable, .fullSizeContentView], backing: .buffered, defer: false)
            panel.titleVisibility = .hidden
            panel.titlebarAppearsTransparent = true
            panel.titlebarSeparatorStyle = .none
            panel.tabbingMode = .disallowed
            panel.setPinned(true)
            panel.onCloseRequest = { [weak self] in self?.closeIfTransient() }
            panel.acceptsPointer = { [weak self] in self?.flight?.acceptsPointer ?? true }
            panel.isFloatingPanel = true
            panel.hidesOnDeactivate = false
            panel.becomesKeyOnlyIfNeeded = false
            panel.level = .statusBar
            panel.collectionBehavior = [.transient, .moveToActiveSpace, .fullScreenAuxiliary]
            panel.identifier = NSUserInterfaceItemIdentifier("SZUConnect.panel")
            panel.isOpaque = false
            panel.backgroundColor = .clear
            panel.hasShadow = true
            win = panel
        }
        win.appearance = currentAppearance
        win.title = SharedCopy.t("app.name")
        win.setFrame(frame, display: false)
        win.isReleasedWhenClosed = false
        win.animationBehavior = .none
        resizing = false
        resizeStart = nil
        session.detached = detached
        window = win
        let motion = PanelWindowMotion(win)
        self.motion = motion
        motion.prepare()
        measured = 0
        anchor = NSPoint(x: frame.minX, y: frame.maxY)
        let root = MenuBarPanel(session, usesGlass: !detached) { [weak self, weak win] h in
            DispatchQueue.main.async {
                guard let self, let win, win === self.window else { return }
                self.measured = h
                self.sizeToContent()
            }
        }
        let area = NSRect(origin: .zero, size: frame.size)
        let host = NSHostingView(rootView: root)
        host.sizingOptions = []
        host.frame = area
        host.autoresizingMask = [.width, .height]
        if detached {
            let effect = NSVisualEffectView(frame: area)
            effect.state = .active
            effect.blendingMode = .behindWindow
            effect.material = .windowBackground
            effect.addSubview(host)
            win.contentView = effect
        } else {
            win.contentView = StatusPanelSurface(frame: area, content: host)
        }
        win.autorecalculatesKeyViewLoop = true
        win.delegate = self
        if detached {
            bringForward(win)
        } else {
            outside = NSEvent.addGlobalMonitorForEvents(matching: [.leftMouseDown, .rightMouseDown, .otherMouseDown]) { [weak self] _ in
                MainActor.assumeIsolated { self?.dismissOutside() }
            }
            win.makeKeyAndOrderFront(nil)
        }
        activate(refresh: refresh)
        if detached { motion.reveal() }
        else { unfold(win) }
    }

    private func sizeToContent(animate: Bool = true) {
        guard let win = window, measured > 0, !resizing, drag == nil, !win.isMiniaturized,
              let screen = (session.detached ? nil : statusItem?.button?.window?.screen) ?? win.screen ?? NSScreen.main else { return }
        let top = anchor ?? NSPoint(x: win.frame.minX, y: win.frame.maxY)
        var target = DashboardLayout.fit(width: win.frame.width, height: measured, top: top, visible: screen.visibleFrame)
        let headroom = (win.contentView as? StatusPanelSurface)?.headroom ?? 0
        target.size.height += headroom
        let minHeight = session.lower == nil || session.form != nil ? target.height : min(244, target.height)
        motion?.resize(target, duration: animate && headroom == 0 ? PanelWindowMotion.panelDuration : 0,
                       minimum: session.detached ? NSSize(width: 300, height: minHeight) : nil,
                       curve: session.lower != nil && session.form == nil ? .move : .resize)
    }

    func beginPull(_ location: NSPoint) {
        guard let panel = window as? ConnectionPanel, session.visible, !session.detached,
              flight?.closing != true, allowed else { return }
        motion?.cancel()
        flight?.settle()
        panel.pulling = true
        drag = PanelPull(origin: location, frame: panel.frame)
    }

    func pull(to point: NSPoint) {
        guard let panel = window as? ConnectionPanel, let drag else { return }
        let change = drag.update(point, detached: session.detached)
        if change.detach && !session.detached {
            if let outside { NSEvent.removeMonitor(outside); self.outside = nil }
            restoreIndicator()
            session.detached = true
            panel.setPinned(false)
            measured = max(measured, drag.frame.height) + DashboardLayout.titlebarInset
            panel.setFrame(change.frame, display: false)
            panel.contentView?.layoutSubtreeIfNeeded()
        } else {
            panel.setFrameOrigin(change.frame.origin)
        }
    }

    func endPull() {
        guard let drag, let panel = window else { return }
        self.drag = nil
        if let panel = panel as? ConnectionPanel { panel.pulling = false }
        if session.detached {
            (panel as? NSPanel)?.isFloatingPanel = false
            configureDetached(panel)
            anchor = NSPoint(x: panel.frame.minX, y: panel.frame.maxY)
            panel.level = .normal
            bringForward(panel)
            dock.scheduleSynchronization()
        } else {
            anchor = NSPoint(x: drag.frame.minX, y: drag.frame.maxY)
        }
        sizeToContent()
    }

    func windowWillResize(_ sender: NSWindow, to size: NSSize) -> NSSize {
        if sender === window && !session.detached && sender.inLiveResize { return sender.frame.size }
        return size
    }

    func windowShouldZoom(_ window: NSWindow, toFrame newFrame: NSRect) -> Bool {
        guard window === self.window else { return true }
        guard session.detached else { return false }
        motion?.cancel()
        let expand = window.frame.width < DashboardLayout.splitWidth
        var frame = window.frame
        frame.size.width = expand ? DashboardLayout.expandedWidth : DashboardLayout.defaultWindowSize.width
        if session.form == nil {
            session.switchSection(expand ? .history : nil, toggle: false)
            session.listHeight = expand ? 300 : nil
        }
        let screen = window.screen?.visibleFrame ?? frame
        let top = NSPoint(x: frame.minX, y: frame.maxY)
        frame = DashboardLayout.fit(width: frame.width, height: frame.height, top: top, visible: screen)
        anchor = NSPoint(x: frame.minX, y: frame.maxY)
        window.setFrame(frame, display: true)
        return false
    }

    func windowWillStartLiveResize(_ notification: Notification) {
        // Only a pointer resize on the detached window may change the list height.
        guard notification.object as? NSWindow === window, let win = window,
              session.detached, sizingWithPointer else { return }
        motion?.cancel()
        resizing = true
        resizeStart = (win.frame.height, session.lower == nil ? 0 : max(86, win.frame.height - (win.frame.width >= 560 ? 180 : 220)))
    }

    func windowDidResize(_ notification: Notification) {
        session.walkthrough.invalidatePosition()
        guard resizing, let start = resizeStart, let win = window, notification.object as? NSWindow === win,
              session.form == nil else { return }
        let delta = win.frame.height - start.height
        if session.lower == nil && delta > 36 { session.switchSection(.history) }
        if session.lower != nil { session.listHeight = max(80, start.list + delta) }
    }

    func windowDidEndLiveResize(_ notification: Notification) {
        guard resizing, let win = window, notification.object as? NSWindow === win else { return }
        resizing = false
        resizeStart = nil
        savedWidth = win.frame.width
        anchor = NSPoint(x: win.frame.minX, y: win.frame.maxY)
        sizeToContent(animate: false)
    }

    func windowDidMove(_ notification: Notification) { session.walkthrough.invalidatePosition() }
    func windowWillMove(_ notification: Notification) {
        if let win = notification.object as? NSWindow {
            if win === window, session.detached, drag == nil { motion?.settle(); anchor = nil }
            if let key = utilityKey(for: notification) { utilityMotion[key]?.settle() }
        }
    }
    private func utilityKey(for notification: Notification) -> PanelUtility? {
        guard let win = notification.object as? NSWindow else { return nil }
        return utilities.first(where: { $0.value === win })?.key
    }
    func windowWillBeginSheet(_ notification: Notification) {
        session.walkthrough.finish()
        if notification.object as? NSWindow === window { flight?.settle() }
        if let key = utilityKey(for: notification) { utilityMotion[key]?.settle() }
    }
    func windowDidEndSheet(_ notification: Notification) {
        if let key = utilityKey(for: notification) { resizeUtility(key, animate: false) }
    }
    func windowDidChangeScreen(_ notification: Notification) {
        if let key = utilityKey(for: notification) { resizeUtility(key, animate: false); return }
        if notification.object as? NSWindow === window { realignOnScreen() }
    }
    private func realignOnScreen() {
        session.walkthrough.invalidatePosition()
        guard let win = window, !resizing, drag == nil else { return }
        flight?.settle()
        guard win === window else { return }
        let pinnedScreen = session.detached ? nil : statusItem?.button?.window?.screen
        if let screen = pinnedScreen ?? win.screen { session.displayHeight = screen.visibleFrame.height }
        let current = NSPoint(x: win.frame.minX, y: win.frame.maxY)
        anchor = session.detached ? current : (statusAnchor ?? current)
        sizeToContent(animate: false)
    }

    func windowDidChangeOcclusionState(_ notification: Notification) {
        guard let win = notification.object as? NSWindow,
              !win.isVisible || !win.occlusionState.contains(.visible) else { return }
        if win === window {
            motion?.settle()
            flight?.settle()
        }
        else if let key = utilityKey(for: notification) { utilityMotion[key]?.settle() }
    }
    func windowDidMiniaturize(_ notification: Notification) {
        if let win = notification.object as? NSWindow { session.walkthrough.close(win) }
        if let key = utilityKey(for: notification) { utilityMotion[key]?.settle(); return }
        guard notification.object as? NSWindow === window else { return }
        motion?.settle()
        session.visible = false
        session.draft.hidePassword()
    }
    func windowDidDeminiaturize(_ notification: Notification) {
        if let key = utilityKey(for: notification) { resizeUtility(key, animate: false); return }
        guard notification.object as? NSWindow === window else { return }
        if !session.visible { activate() }
        sizeToContent(animate: false)
    }
    func windowDidResignKey(_ notification: Notification) {
        session.draft.hidePassword()
        guard let win = window, notification.object as? NSWindow === win, !session.detached else { return }
        // A click in progress belongs to the status button. Merely hovering
        // there must not suppress dismissal on a keyboard focus change.
        if NSEvent.pressedMouseButtons & 3 != 0, statusRect?.contains(NSEvent.mouseLocation) == true { return }
        DispatchQueue.main.async { [weak self, weak win] in
            guard let self, let win, self.window === win, !win.isKeyWindow else { return }
            self.closeIfTransient()
        }
    }
    private func dismissOutside() {
        // The menu extra can deliver the same click through the global monitor
        // first, then through the button action when the mouse is released.
        if statusRect?.contains(NSEvent.mouseLocation) == true { return }
        closeIfTransient()
    }

    private func closeIfTransient() {
        guard let window, !session.detached, window.attachedSheet == nil, !alertOpen,
              !menuOpen, !PanelChoiceMenu.tracking, drag == nil, !model.isMaintaining, NSApp.modalWindow == nil else { return }
        guard flight?.closing != true else { return }
        session.walkthrough.close(window)
        guard let flight, let rect = statusRect, !session.draft.revealed, !PanelWindowMotion.reduced else {
            window.close()
            return
        }
        // A pending resize must not overwrite the return flight’s reserved height.
        motion?.cancel(restoringOpacity: false)
        window.ignoresMouseEvents = true
        flight.move(opening: false, point: NSPoint(x: rect.midX, y: rect.midY), mark: currentMark) { [weak self, weak window] in
            guard let self, let window, window === self.window else { return }
            window.close()
        }
        // An instantaneous close already dismissed the session in windowWillClose.
        if session.visible { session.dismiss() }
    }
    static func closePreferencesOnEscape(_ session: PanelSession, editingText: Bool) -> Bool {
        guard session.preferences.renaming == nil else { return false }
        return !editingText || (session.preferences.tab == .account && session.draft.dirty(session.model))
    }

    func windowShouldClose(_ sender: NSWindow) -> Bool {
        guard sender === utilities[.preferences], !model.isMaintaining else { return true }
        guard sender.attachedSheet == nil else { return false }
        guard session.draft.dirty(model) else { return true }
        let alert = NSAlert()
        alert.messageText = SharedCopy.t("workspace.panel.unsavedTitle")
        alert.informativeText = SharedCopy.t("workspace.panel.unsavedDetail")
        alert.addButton(withTitle: SharedCopy.t("action.save")).isEnabled =
            session.draft.complete && model.permitsLocalUIChanges && !model.busy
        alert.addButton(withTitle: SharedCopy.t("action.cancel")).keyEquivalent = "\u{1b}"
        alert.addButton(withTitle: SharedCopy.t("workspace.panel.unsavedDrop"))
        alertOpen = true
        alert.beginSheetModal(for: sender) { [weak self, weak sender] response in
            guard let self, let sender else { return }
            self.alertOpen = false
            switch response {
            case .alertFirstButtonReturn:
                if self.session.draft.save(self.model) { sender.close() }
            case .alertThirdButtonReturn:
                self.session.draft.load(self.model)
                sender.close()
            default: break
            }
        }
        return false
    }

    func windowWillClose(_ notification: Notification) {
        guard let win = notification.object as? NSWindow else { return }
        session.walkthrough.close(win)
        if (win !== window || session.detached), !PanelWindowMotion.reduced,
           win.alphaValue == 1, !session.draft.revealed, !model.isMaintaining {
            win.animationBehavior = .utilityWindow
        }
        if win === window {
            if let outside { NSEvent.removeMonitor(outside); self.outside = nil }
            restoreIndicator()
            window = nil
            resizing = false
            sizingWithPointer = false
            resizeStart = nil
            motion?.cancel(restoringOpacity: false)
            motion = nil
            drag = nil
            if session.detached { savedWidth = win.frame.width }
            if session.visible { session.dismiss() }
            if listening && session.detached { explainBackgroundOnce() }
            session.detached = false
            session.listHeight = nil
            anchor = nil
        } else if let utility = utilities.first(where: { $0.value === win })?.key {
            if utility == .preferences {
                switch session.updates.phase {
                case .downloading, .verifying, .installing: session.updates.cancel()
                default: break
                }
            }
            utilityMotion.removeValue(forKey: utility)?.cancel()
            utilitySizes[utility] = nil
            utilities[utility] = nil
            session.draft.hidePassword()
        }
        win.delegate = nil
        dock.scheduleSynchronization()
    }
    private func explainBackgroundOnce() {
        guard let defaults = model.userInterfaceDefaults, !defaults.bool(forKey: "didExplainBackground"),
              let button = statusItem?.button else { return }
        defaults.set(true, forKey: "didExplainBackground")
        let pop = NSPopover()
        pop.behavior = .transient
        pop.contentViewController = NSHostingController(rootView: Text(SharedCopy.t("workspace.panel.stillRunning")).padding(.horizontal, 12).padding(.vertical, 9))
        tip = pop
        pop.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
        DispatchQueue.main.asyncAfter(deadline: .now() + 3) { [weak pop] in pop?.close() }
    }

    func showMore() {
        guard let win = window, let content = win.contentView, allowed else { return }
        let offset: CGFloat = session.detached ? 58 : 34
        popMenu(at: NSPoint(x: max(2, content.bounds.width - 205), y: content.bounds.height - offset), in: content, status: false)
    }

    func menu(status: Bool) -> NSMenu {
        let menu = NSMenu()
        menu.autoenablesItems = false
        func add(_ command: PanelCommand, _ title: String, enabled: Bool = true, selected: Bool = false) {
            let item = NSMenuItem(title: title, action: #selector(selectedItem(_:)), keyEquivalent: command.key)
            item.target = self
            item.tag = command.rawValue
            item.isEnabled = enabled && !model.isMaintaining
            item.state = selected ? .on : .off
            if command == .full {
                item.isAlternate = true
                item.keyEquivalentModifierMask = [.command, .option]
            }
            menu.addItem(item)
        }
        if status && !showing {
            add(.show, SharedCopy.t("action.showWindow"))
            menu.addItem(.separator())
        }
        let available = !model.busy && !model.systemPathIsChecking
        let check = session.canCheck
        add(.check, SharedCopy.t("workspace.panel.check"), enabled: check)
        add(.full, SharedCopy.t("probe.complete.title"), enabled: check)
        add(.login, SharedCopy.t("action.login"), enabled: available && session.mayEdit && model.networkAvailable)
        menu.addItem(.separator())
        let split = session.lower != nil && (window?.frame.width ?? 0) >= DashboardLayout.splitWidth
        add(.history, SharedCopy.t("workspace.panel.history"), selected: session.form == nil && (split || session.lower == .history))
        add(.details, SharedCopy.t("connection.tile.network"), selected: session.form == nil && (split || session.lower == .details))
        menu.addItem(.separator())
        add(.preferences, SharedCopy.t("workspace.routeSetting"))
        add(.help, SharedCopy.t("action.help"))
        let updateTitle = session.updates.release.map {
            SharedCopy.f("workspace.updates.found", ["version": $0.version.text])
        } ?? SharedCopy.t("workspace.updates.menu")
        add(.updates, updateTitle, enabled: session.updates.permitted)
        add(.about, SharedCopy.t("about.title"))
        menu.addItem(.separator())
        add(.quit, SharedCopy.t("tray.quit"))
        return menu
    }

    private func popMenu(at point: NSPoint, in view: NSView, status: Bool) {
        menuOpen = true
        menu(status: status).popUp(positioning: nil, at: point, in: view)
        menuOpen = false
        scheduleUpdate()
    }
    @objc private func selectedItem(_ sender: NSMenuItem) {
        guard let command = PanelCommand(rawValue: sender.tag) else { return }
        DispatchQueue.main.async { [weak self] in self?.perform(command) }
    }

    private func handle(_ event: NSEvent) -> Bool {
        if alertOpen, event.type == .keyDown, [53, 36, 76].contains(event.keyCode),
           let cancelButton, cancelButton.window?.isKeyWindow == true {
            if !event.isARepeat { cancelButton.performClick(nil) }
            return true
        }
        guard !menuOpen, !PanelChoiceMenu.tracking, !alertOpen else { return false }
        // AppKit may release a view's mouse capture when its titlebar becomes
        // visible. Finish the original drag here, even after that transition.
        if event.type == .leftMouseDragged {
            guard drag != nil, let source = event.window, source === window else { return false }
            pull(to: source.convertPoint(toScreen: event.locationInWindow))
            return true
        }
        if event.type == .leftMouseUp {
            sizingWithPointer = false
            guard drag != nil else { return false }
            endPull()
            return true
        }
        if event.type != .keyDown {
            if session.walkthrough.owns(event.window) { return false }
            sizingWithPointer = false
            if event.type == .leftMouseDown, let win = window, win === event.window, session.detached {
                let interior = NSRect(origin: .zero, size: win.frame.size).insetBy(dx: 6, dy: 6)
                sizingWithPointer = !interior.contains(event.locationInWindow)
            }
            if event.window !== window, event.window !== statusItem?.button?.window,
               event.window?.parent !== window, event.window?.sheetParent !== window { dismissOutside() }
            return false
        }
        guard let win = NSApp.keyWindow ?? event.window, allowed else { return false }
        // The input method owns Return and Escape during composition. Neither
        // committing a candidate nor cancelling it may submit or close the form.
        if let editor = win.firstResponder as? NSTextView, editor.hasMarkedText(),
           !event.modifierFlags.contains(.command) { return false }
        if session.walkthrough.active && event.modifierFlags.intersection([.command, .option, .control, .shift]).isEmpty {
            if event.keyCode == 53 { session.walkthrough.navigate(0); return true }
            if win !== utilities[.preferences], !(win.firstResponder is NSTextView), [123, 124].contains(event.keyCode) {
                if !event.isARepeat { session.walkthrough.navigate(event.keyCode == 123 ? -1 : 1) }
                return true
            }
        }
        let panel = win === window
        if panel, flight?.closing == true, event.modifierFlags.contains(.command) == false { return true }
        if event.keyCode == 53, win === utilities[.preferences], win.attachedSheet == nil,
           Self.closePreferencesOnEscape(session, editingText: win.firstResponder is NSTextView) {
            win.performClose(nil)
            return true
        }
        if event.keyCode == 53 && panel {
            if !session.escape(width: win.contentLayoutRect.width) { win.performClose(nil) }
            return true
        }
        let modifiers = event.modifierFlags.intersection([.command, .option, .shift, .control])
        guard let key = event.charactersIgnoringModifiers?.lowercased() else { return false }
        if modifiers == .command && key == "w" && (panel || utilities.values.contains(win)) {
            win.performClose(nil)
            return true
        }
        if modifiers == [.command, .shift] && key == "?" { perform(.help); return true }
        guard modifiers == .command || (modifiers == [.command, .option] && key == "r") else { return false }
        if let item = PanelCommand.allCases.first(where: { $0.key == key && !key.isEmpty && $0 != .full }) {
            if !event.isARepeat { perform(modifiers.contains(.option) ? .full : item) }
            return true
        }
        return false
    }

    func perform(_ command: PanelCommand) {
        guard allowed else { return }
        switch command {
        case .preferences:
            if session.walkthrough.active { openPreferences(.account) }
            else { openUtility(.preferences) }
        case .help: openUtility(.help)
        case .updates:
            guard session.updates.permitted else { return }
            openPreferences(.general)
            if session.updates.release == nil { session.updates.check() }
        case .about: openUtility(.about)
        case .quit:
            requestQuit(Self.quitAction(session, fromMenu: true))
        case .check, .full:
            if !showing { present(refresh: false) }
            session.check(full: command == .full)
        case .login:
            if !showing { present(refresh: false) }
            session.requestLogin()
        case .history, .details, .search:
            let visible = showing
            if !visible { present() }
            let section: PanelSection = command == .details ? .details : .history
            let split = (window?.frame.width ?? 0) >= DashboardLayout.splitWidth
            if split && session.walkthrough.active {
                session.switchSection(section, toggle: false)
            } else if visible && split && session.lower != nil && command != .search && session.form == nil {
                session.switchSection(nil)
            } else {
                session.switchSection(section, toggle: visible && command != .search && session.form == nil)
            }
            if session.walkthrough.active {
                if session.lower == .details {
                    session.station = .link
                    session.walkthrough.follow(.link)
                } else { session.walkthrough.follow(session.lower == nil ? .more : .history) }
            }
            if command == .details { session.history.search(false) }
            if command == .search { session.history.search(true) }
        case .show: present()
        }
    }

    func openPreferences(_ tab: PreferencePane, direct: Bool = false) {
        guard allowed else { return }
        if session.walkthrough.active && session.walkthrough.step?.pane != tab {
            session.walkthrough.follow(tab.guideStop)
        }
        session.preferences.tab = tab
        openUtility(.preferences)
        if direct {
            DispatchQueue.main.async { [weak self] in self?.session.preferences.direct = true }
        }
    }
    // Remember measurements arriving while a sheet is attached or the window
    // is minimized. SwiftUI won't report the same size again on return.
    private func resizeUtility(_ key: PanelUtility, animate: Bool) {
        guard let win = utilities[key], let size = utilitySizes[key],
              !win.isMiniaturized, win.attachedSheet == nil, let screen = win.screen ?? NSScreen.main else { return }
        let top = NSPoint(x: win.frame.midX - size.width / 2, y: win.frame.maxY)
        var frame = DashboardLayout.fit(width: size.width, height: size.height, top: top, visible: screen.visibleFrame)
        frame.size.width = min(size.width, screen.visibleFrame.width)
        utilityMotion[key]?.resize(frame, duration: animate ? PanelWindowMotion.paneDuration : 0,
                                   curve: key == .preferences ? .move : .resize)
    }

    func openUtility(_ utility: PanelUtility) {
        guard allowed else { return }
        tip?.close()
        if session.walkthrough.active && (utility != .preferences || session.walkthrough.step?.pane == nil) {
            session.walkthrough.finish()
        }
        closeIfTransient()
        if let existing = utilities[utility] {
            bringForward(existing)
            return
        }
        let frame = NSRect(origin: .zero, size: utility.initialSize)
        let win = NSWindow(contentRect: frame,
                           styleMask: [.titled, .closable, .miniaturizable, .fullSizeContentView],
                           backing: .buffered, defer: false)
        win.appearance = currentAppearance
        win.title = switch utility {
        case .preferences: SharedCopy.t("nav.settings")
        case .help: SharedCopy.t("workspace.panel.helpTitle")
        case .about: SharedCopy.t("about.title")
        }
        win.titleVisibility = .hidden
        win.titlebarAppearsTransparent = true
        win.titlebarSeparatorStyle = .none
        win.tabbingMode = .disallowed
        win.isReleasedWhenClosed = false
        win.animationBehavior = .none
        win.identifier = NSUserInterfaceItemIdentifier("SZUConnect." + String(describing: utility))
        win.delegate = self
        utilities[utility] = win
        let motion = PanelWindowMotion(win)
        utilityMotion[utility] = motion
        motion.prepare()
        let content = PanelUtilityView(session: session, utility: utility) { [weak win, weak self] width, height in
            DispatchQueue.main.async {
                guard let self, let win, win === self.utilities[utility] else { return }
                self.utilitySizes[utility] = NSSize(width: width, height: height)
                self.resizeUtility(utility, animate: true)
            }
        }
        let host = NSHostingView(rootView: content)
        host.sizingOptions = []
        win.autorecalculatesKeyViewLoop = true
        win.contentView = host
        win.setFrame(frame, display: false)
        win.center()
        bringForward(win)
        motion.reveal()
        scheduleUpdate()
    }

    enum QuitAction { case proceed, unsaved, stopMonitoring, progress }
    private var discardConfirmed = false

    private var quitDraft: (String, String, CampusArea, String, String?, String?) {
        let preferences = session.preferences
        return (session.draft.account, session.draft.password, session.draft.area, preferences.websiteInput,
                preferences.renaming, preferences.networkNameDraft?.name)
    }

    static func quitAction(_ session: PanelSession, fromMenu: Bool, discard: Bool = false) -> QuitAction {
        if session.report.busy || session.updates.phase == .installing { return .progress }
        if !discard && session.hasPendingEdits { return .unsaved }
        return fromMenu && session.enabled ? .stopMonitoring : .proceed
    }

    func terminationReply(_ app: NSApplication) -> NSApplication.TerminateReply {
        if session.updates.relaunchScheduled { return .terminateNow }
        guard !alertOpen, model.maintenanceState != .stopping, app.modalWindow == nil,
              !app.windows.contains(where: { $0.attachedSheet != nil || $0.sheetParent != nil }) else { return .terminateCancel }
        // A failed uninstall leaves monitoring paused even after its sheet closes.
        if model.isMaintaining { return .terminateNow }
        let action = Self.quitAction(session, fromMenu: false, discard: discardConfirmed)
        if action == .proceed { return .terminateNow }
        // Let AppKit finish the current termination request before presenting UI.
        DispatchQueue.main.async { [weak self] in
            guard let self, self.allowed, Self.quitAction(self.session, fromMenu: false) == action else { return }
            self.requestQuit(action)
        }
        return .terminateCancel
    }

    private func requestQuit(_ action: QuitAction) {
        switch action {
        case .proceed: NSApp.terminate(nil)
        case .progress: openPreferences(.general)
        case .unsaved, .stopMonitoring:
            if alertTarget == nil { present(refresh: false) }
            let reviewed = quitDraft
            let detail = SharedCopy.t(action == .unsaved ? "workspace.panel.unsavedExit" : "workspace.panel.exitDetail")
            confirm(title: SharedCopy.t("workspace.panel.exitTitle"), detail: detail, action: SharedCopy.t("tray.quit")) { [weak self] in
                // AppKit still attaches the old sheet during its completion handler.
                DispatchQueue.main.async { [weak self] in
                    guard let self, self.allowed else { return }
                    self.discardConfirmed = action == .unsaved && reviewed == self.quitDraft
                    defer { self.discardConfirmed = false }
                    NSApp.terminate(nil)
                }
            }
        }
    }

    private var alertTarget: NSWindow? {
        if let key = NSApp.keyWindow, !session.walkthrough.owns(key), key.sheetParent == nil, key.isVisible, key !== window || showing { return key }
        return utilities.values.first(where: \.isVisible) ?? (showing ? window : nil)
    }
    func confirm(title: String, detail: String, action: String, destructive: Bool = false,
                 completion: @escaping () -> Void) {
        guard allowed, let target = alertTarget, target.attachedSheet == nil else { return }
        let alert = NSAlert()
        alert.messageText = title
        alert.informativeText = detail
        let cancel = alert.addButton(withTitle: SharedCopy.t("action.cancel"))
        let proceed = alert.addButton(withTitle: action)
        proceed.hasDestructiveAction = destructive
        cancelButton = cancel
        cancel.keyEquivalent = "\r"
        proceed.keyEquivalent = ""
        alert.window.defaultButtonCell = cancel.cell as? NSButtonCell
        alertOpen = true
        alert.beginSheetModal(for: target) { [weak self] response in
            guard let self else { return }
            self.cancelButton = nil
            self.alertOpen = false
            if response == .alertSecondButtonReturn && !self.model.isMaintaining { completion() }
            self.scheduleUpdate()
        }
    }
    private func presentError() {
        guard let message = model.errorMessage, let target = alertTarget, target.attachedSheet == nil else { return }
        let alert = NSAlert()
        alert.messageText = SharedCopy.t("app.name")
        alert.informativeText = message
        alert.addButton(withTitle: SharedCopy.t("workspace.panel.ok"))
        alertOpen = true
        model.errorMessage = nil
        alert.beginSheetModal(for: target) { [weak self] _ in
            self?.alertOpen = false
            self?.scheduleUpdate()
        }
    }

    func refreshNotificationAccess() { notices.refreshAccess() }
    func testUpdateNotice() { notices.testUpdateNotice() }
    func requestNotifications(_ enabled: Bool) { notices.setEnabled(enabled) }
    func prepareForMaintenance() {
        session.walkthrough.finish()
        notices.updateAvailable(nil)
        session.updates.stop()
        wave.stop()
        session.cancelExport()
        session.draft.hidePassword()
        expiry?.invalidate()
        tip?.close()
        if session.alertsEnabled { notices.clear() }
    }
    func shutdown() {
        session.walkthrough.finish()
        session.updates.stop()
        wave.stop()
        flight?.cancel()
        flight = nil
        motion?.cancel()
        utilityMotion.values.forEach { $0.cancel() }
        listening = false
        expiry?.invalidate()
        subscriptions.removeAll()
        if let monitor { NSEvent.removeMonitor(monitor); self.monitor = nil }
        if let outside { NSEvent.removeMonitor(outside); self.outside = nil }
        if let statusItem { NSStatusBar.system.removeStatusItem(statusItem); self.statusItem = nil }
    }
}
#endif
