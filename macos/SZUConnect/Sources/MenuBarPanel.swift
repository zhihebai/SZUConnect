#if os(macOS)
import SwiftUI
import AppKit

/// Measured at the actual window width. A large type setting may change the
/// natural height without changing the user's width or display.
struct PanelContentHeight: PreferenceKey {
    static let defaultValue: CGFloat = 0
    static func reduce(value: inout CGFloat, nextValue: () -> CGFloat) { value = max(value, nextValue()) }
}

extension View {
    func reportPanelHeight() -> some View {
        background {
            GeometryReader { proxy in
                Color.clear.preference(key: PanelContentHeight.self, value: proxy.size.height)
            }
        }
    }
}

/// The controls move as a group. Fade the names in place once a complete
/// line fits, so a reversal never exposes the bottom half of a glyph.
private struct StationReveal<Names: View>: ViewModifier, Animatable {
    var inset: CGFloat
    let names: Names
    var animatableData: CGFloat {
        get { inset }
        set { inset = newValue }
    }

    func body(content: Content) -> some View {
        content.offset(y: -inset)
            .overlay(alignment: .top) {
                names.opacity(max(0, 1 - inset / 10))
                    .transaction { $0.animation = nil }
                    .allowsHitTesting(inset < 1)
            }
    }
}

struct MenuBarPanel: View {
    @ObservedObject private var session: PanelSession
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    private var palette = PanelPalette()
    private let usesGlass: Bool
    var onHeight: (CGFloat) -> Void
    init(_ session: PanelSession, usesGlass: Bool = false, onHeight: @escaping (CGFloat) -> Void = { _ in }) {
        self.session = session
        self.usesGlass = usesGlass
        self.onHeight = onHeight
    }

    var body: some View {
        // Window height changes every frame. Only width changes the content layout.
        GeometryReader { box in
            PanelContents(session: session, model: session.model, wifi: session.model.wifiRecovery,
                          width: max(DashboardLayout.minimumWindowSize.width, box.size.width))
        }
        .onPreferenceChange(PanelContentHeight.self) { height in
            if height.isFinite, height > 0 { onHeight(height.rounded(.up)) }
        }
        .background(usesGlass && !session.detached ? palette.floatingSurface : palette.surface)
        .ignoresSafeArea()
        .appAppearance(session.appearance)
        .transaction { transaction in if reduceMotion { transaction.disablesAnimations = true } }
    }
}

private struct PanelContents: View {
    @ObservedObject var session: PanelSession
    @ObservedObject var model: AppModel
    @ObservedObject var wifi: WiFiRecoveryController
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    private var palette = PanelPalette()
    @State private var scrub: PanelTimeline.Point?
    @State private var lowerTop: CGFloat = 0
    private static let panelSpace = "dashboardContent"
    @ScaledMetric(relativeTo: .body) private var scale: CGFloat = 1
    let width: CGFloat

    var body: some View {
        let wide = session.detached && width >= DashboardLayout.splitWidth
        let reading = session.reading
        let historyOpen = session.showsHistory(width: width)
        let detailsOpen = session.form == nil && session.lower == .details && !wide
        let timeline = historyOpen ? session.refreshedTimeline() : nil
        let names = reading.position != .connected && reading.position != .disconnected && !historyOpen
        VStack(spacing: 0) {
            header(reading, wide: wide)
            LinkLine(reading: reading, history: timeline, selection: session.history.selected, visible: session.visible,
                     scrub: $scrub, canCheck: session.canCheck,
                     detailsVisible: detailsOpen,
                     activeStation: detailsOpen ? session.station : nil,
                     station: { if session.visible { session.show($0) } },
                     activate: { if session.visible { session.check() } }, select: { session.history.jump(to: $0) })
                .overlay(alignment: .bottom) {
                    if let first = timeline?.points.first?.sample.date { TimelineEnds(first: first, now: model.presentationDate) }
                }
                .annotate(.signal, session)
                .padding(.top, 3)
            // Only the offset interpolates. Report the final height once.
            let clearance = 16 * scale + 10
            let inset = names ? 0 : clearance
            VStack(spacing: 0) {
                Color.clear.frame(height: clearance)
                if !wide && session.form == nil {
                    footer(reading, wide: false)
                        .padding(.leading, 16).padding(.trailing, 13).padding(.bottom, 11)
                } else if wide { Color.clear.frame(height: 8) }
                if let question = reading.question, session.form == nil, session.lower == nil {
                    let revision = model.networkRevision
                    PanelQuestion(question: question) { session.perform($0, from: reading, revision: revision) }
                        .panelFade().id("\(revision)-\(question.title)")
                }
                if let version = session.updates.announcement, session.form == nil, session.lower == nil, reading.question == nil {
                    Color.panelHair.frame(height: 0.5)
                    HStack(spacing: 6) {
                        Button { session.owner?.perform(.updates) } label: {
                            HStack(spacing: 6) {
                                Text(SharedCopy.f("workspace.updates.found", ["version": version]))
                                    .panelFont(12, weight: .medium).fixedSize(horizontal: false, vertical: true)
                                Spacer(minLength: 0)
                                Text(SharedCopy.t("workspace.updates.view")).panelFont(12)
                                    .foregroundStyle(palette.accentText).fixedSize()
                            }
                            .frame(minHeight: 28)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .accessibilityIdentifier("panel.showUpdate")
                        SmallSymbol(symbol: .close, title: SharedCopy.t("workspace.updates.dismiss"), size: 10) {
                            session.updates.dismissAnnouncement()
                        }
                        .accessibilityIdentifier("panel.dismissUpdate")
                    }
                    .padding(.leading, 16).padding(.trailing, 10).padding(.vertical, 4)
                    .panelFade(0.2)
                }
                VStack(spacing: 0) {
                    if let purpose = session.form {
                        Color.panelHair.frame(height: 0.5)
                        PanelAccountForm(session: session, purpose: purpose).annotate(.automatic, session).panelFade().id(purpose)
                    } else if let section = session.lower {
                        Color.panelHair.frame(height: 0.5)
                            .onGeometryChange(for: CGFloat.self) {
                                $0.frame(in: .named(Self.panelSpace)).maxY
                            } action: { lowerTop = $0 }
                        let available = max(1, floor(session.displayHeight - lowerTop))
                        let maxHeight = min(session.listHeight ?? DashboardLayout.listLimit, max(1, available - 32))
                        if wide {
                            HStack(alignment: .top, spacing: 0) {
                                PanelHistory(session: session, timeline: timeline ?? PanelTimeline(), maxHeight: maxHeight, split: true)
                                    .frame(width: floor(width * 1.15 / 2.15))
                                Color.panelHair.frame(width: 0.5)
                                PanelDetails(session: session, available: available, split: true)
                            }
                        } else if section == .history {
                            PanelHistory(session: session, timeline: timeline ?? PanelTimeline(), maxHeight: maxHeight, split: false)
                        } else {
                            PanelDetails(session: session, available: available).panelFade()
                        }
                    }
                }
                // Keep outgoing rows while their window folds shut. Switching
                // pages must never composite two sets of text on top of each other.
                .animation(reduceMotion || session.lower != nil || session.form != nil ? nil : .easeOut(duration: 0.23),
                           value: session.lower != nil)
            }
            .animation(reduceMotion ? nil : PanelEase.resize(PanelWindowMotion.panelDuration)) {
                $0.modifier(StationReveal(inset: inset, names: stations(reading, detailsOpen: detailsOpen)))
            }
            .padding(.bottom, -inset)
        }
        .frame(width: width, alignment: .topLeading)
        .coordinateSpace(name: Self.panelSpace)
        .fixedSize(horizontal: false, vertical: true)
        .reportPanelHeight()
        .panelFont()
        .foregroundStyle(Color.panelInk)
        .disabled(model.isMaintaining)
        .allowsHitTesting(session.visible)
        .accessibilityHidden(!session.visible)
    }

    @ViewBuilder private func header(_ reading: LinkPresentation, wide: Bool) -> some View {
        HStack(alignment: wide ? .bottom : .center, spacing: 10) {
            VStack(alignment: .leading, spacing: 0) {
                Text(reading.title)
                    .panelFont(20, weight: .semibold)
                    .frame(minHeight: 26 * scale, alignment: .leading)
                    .fixedSize(horizontal: false, vertical: true)
                    .panelFade(from: 0.48).id(reading.title)
                    .accessibilityAddTraits(.isHeader)
                    .accessibilityIdentifier("panel.title")
                    .allowsHitTesting(false)
                Group {
                    if let sample = scrub?.sample {
                        Text(PanelTime.day(sample.date, now: model.presentationDate) + " " + PanelTime.clock(sample.date) + "　" + sample.panelTitle)
                            .monospacedDigit()
                    } else {
                        let text = session.passing(over: reading) ?? reading.subtitle
                        Text(text).accessibilityLabel(text).panelFade(from: 0.48).id(text)
                    }
                }
                .panelFont()
                .foregroundStyle(Color.panelMuted)
                .lineLimit(2)
                .frame(minHeight: 17 * scale, alignment: .leading)
                .accessibilityIdentifier("panel.subtitle")
                .allowsHitTesting(false)
                if let note = reading.note, scrub == nil {
                    Button { session.show(.campus) } label: {
                        HStack(spacing: 2) {
                            Text(note)
                            PanelIcon(.right, size: 8).foregroundStyle(Color.panelMuted)
                        }
                    }.buttonStyle(.plain).panelFont()
                }
            }
            .frame(maxWidth: .infinity, alignment: .leading)
            if wide && session.form == nil { footer(reading, wide: true).fixedSize().offset(y: 2) }
        }
        .padding(.leading, 16)
        .padding(.trailing, wide ? 25 : 44)
        .padding(.top, 14 + (session.detached ? DashboardLayout.titlebarInset : 0))
        .background(PanelDragRegion(owner: session.owner))
        .overlay(alignment: .topTrailing) {
            SmallSymbol(symbol: .more, title: SharedCopy.t("workspace.panel.more")) { session.owner?.showMore() }
                .overlay(alignment: .topTrailing) {
                    if session.updates.announcement != nil {
                        Circle().fill(Color.accentColor).frame(width: 6, height: 6)
                            .allowsHitTesting(false).accessibilityHidden(true)
                    }
                }
                .accessibilityValue(session.updates.release.map {
                    SharedCopy.f("workspace.updates.found", ["version": $0.version.text])
                } ?? "")
                .annotate(.more, session)
                .accessibilityIdentifier("panel.more").padding(.trailing, 10).padding(.top, session.detached ? 7 : 12)
        }
    }

    private func stations(_ reading: LinkPresentation, detailsOpen: Bool) -> some View {
        let hideCampus = reading.position == .uncertain && !detailsOpen
        let active = detailsOpen ? session.station : nil
        return ZStack {
            GeometryReader { bounds in
                HStack(spacing: 0) {
                    StationName(title: model.usingWiredCampusRoute ? SharedCopy.t("memory.kind.ethernet") : model.panelNetworkName,
                                selected: active == .link) { session.show(.link) }
                        .frame(maxWidth: max(0, bounds.size.width * 0.5 - 24 * scale), alignment: .leading)
                    Spacer(minLength: 8)
                    StationName(title: SharedCopy.t("workspace.panel.internet"), selected: active == .internet) { session.show(.internet) }
                }
                .frame(height: bounds.size.height)
            }
            StationName(title: SharedCopy.t("workspace.panel.campus"), selected: active == .campus) { session.show(.campus) }
                .opacity(hideCampus ? 0 : 1)
                .allowsHitTesting(!hideCampus).accessibilityHidden(hideCampus)
                .animation(reduceMotion ? nil : .easeOut(duration: 0.2), value: hideCampus)
        }
        .panelFont(11).foregroundStyle(Color.panelMuted)
        .frame(height: 16 * scale)
        .padding(.horizontal, 16)
        .accessibilityElement(children: .contain)
        .accessibilityHidden(reading.position == .connected || reading.position == .disconnected)
    }

    @ViewBuilder private func footer(_ reading: LinkPresentation, wide: Bool) -> some View {
        let buttons = reading.actions
        let revision = model.networkRevision
        let showQuick = !reading.isActive && !buttons.isEmpty && model.systemPathAvailable
            && !buttons.contains(where: \.isCheck)
        ViewThatFits(in: .horizontal) {
            HStack(spacing: wide ? 16 : 7) {
                automatic(reading).fixedSize()
                if !wide { Spacer(minLength: 0) }
                controls(reading, revision, showQuick).fixedSize()
            }
            VStack(alignment: .leading, spacing: 7) {
                automatic(reading)
                FlowLayout(spacing: 6) { individualButtons(reading, revision, showQuick) }
            }
        }
        .frame(minHeight: 26)
    }

    @ViewBuilder private func automatic(_ reading: LinkPresentation) -> some View {
        if reading.paused {
            Text(SharedCopy.t("workspace.panel.paused"))
                .foregroundStyle(reading.position == .connected ? Color.token("panelOrange") : Color.panelMuted)
                .accessibilityIdentifier("panel.paused")
                .annotate(.automatic, session)
        } else {
            automaticSwitch
        }
    }

    private var automaticSwitch: some View {
        Toggle(SharedCopy.t("workspace.panel.campusAutomatic"), isOn: Binding(get: { session.enabled }, set: { if session.visible { session.setAutomatic($0) } }))
            .toggleStyle(PanelToggle(look: .track))
            .help(SharedCopy.t(session.enabled && model.requiresNetworkConfirmation
                ? "workspace.panel.unguarded" : "workspace.panel.explainAuto"))
            .accessibilityIdentifier("panel.auto")
            .annotate(.automatic, session)
            .disabled(!model.permitsLocalUIChanges || model.networkDecisionPending)
    }

    private func controls(_ reading: LinkPresentation, _ revision: UInt, _ quick: Bool) -> some View {
        HStack(spacing: 6) { individualButtons(reading, revision, quick) }
    }

    @ViewBuilder private func individualButtons(_ reading: LinkPresentation, _ revision: UInt, _ quick: Bool) -> some View {
        if quick {
            SmallSymbol(symbol: .redo, title: SharedCopy.t("workspace.panel.shortcut")) { if session.visible { session.check() } }
                .accessibilityIdentifier("panel.recheck")
        }
        if reading.actions.isEmpty {
            CheckButton(reading: reading, now: model.presentationDate, visible: session.visible,
                        check: { full in if session.visible { session.check(full: full) } },
                        stop: { session.stopDisplayedCheck(revision: revision) })
                .disabled(!reading.isActive && !model.systemPathAvailable)
        }
        ForEach(reading.actions) { action in
            let button = Button(action.label) { session.perform(action, from: reading, revision: revision) }
                .accessibilityIdentifier("panel." + action.rawValue)
                .fixedSize()
                .panelFade(from: 0.48)
            if action.prominent {
                button.buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
            } else {
                button.buttonStyle(PanelButtonStyle())
            }
        }
    }
}

private struct PanelQuestion: View {
    let question: LinkPresentation.Question
    let choose: (LinkAction) -> Void
    var body: some View {
        VStack(alignment: .leading, spacing: 2) {
            Text(question.title).panelFont(13, weight: .semibold).fixedSize(horizontal: false, vertical: true)
                .accessibilityAddTraits(.isHeader)
            Text(question.detail).panelFont(12).foregroundStyle(Color.panelMuted).fixedSize(horizontal: false, vertical: true)
            HStack(spacing: 7) {
                Spacer(minLength: 0)
                ForEach(question.actions) { action in
                    let button = Button(action.label) { choose(action) }
                        .accessibilityIdentifier("panel." + action.rawValue).fixedSize()
                    if action == .allow { button.buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction) }
                    else { button.buttonStyle(PanelButtonStyle()) }
                }
            }
            .padding(.top, 8)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .padding(.horizontal, 16).padding(.top, 11).padding(.bottom, 13)
        .overlay(alignment: .top) { Color.panelHair.frame(height: 0.5) }
        .accessibilityElement(children: .contain)
        .accessibilityIdentifier("panel.question")
    }
}

private struct TimelineEnds: View {
    let first: Date
    let now: Date
    var body: some View {
        HStack {
            Text(PanelTime.day(first, now: now) + " " + PanelTime.clock(first)).monospacedDigit()
            Spacer(minLength: 0)
            Text(SharedCopy.t("workspace.panel.now"))
        }
        .panelFont(11).foregroundStyle(Color.panelMuted)
        .padding(.horizontal, 16).padding(.bottom, 5)
        .allowsHitTesting(false).accessibilityHidden(true)
        .panelFade()
    }
}

/// 站名的点击区域覆盖上方圆点。
private struct StationName: View {
    let title: String
    let selected: Bool
    let action: () -> Void
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var hover = false
    var body: some View {
        Button(action: action) {
            Text(title).lineLimit(1).truncationMode(.tail)
                .panelFont(11, weight: selected ? .semibold : .regular)
                .foregroundStyle(hover || selected ? Color.panelInk : Color.panelMuted)
                .underline(hover)
                .animation(reduceMotion ? nil : .easeOut(duration: 0.12), value: hover)
                .contentShape(Rectangle().inset(by: -4))
        }
        .buttonStyle(.plain)
        .onHover { hover = $0 }
        .accessibilityLabel(SharedCopy.f("workspace.panel.stationHint", ["name": title]))
    }
}

private struct CheckButton: View {
    let reading: LinkPresentation
    let now: Date
    let visible: Bool
    var check: (Bool) -> Void
    var stop: () -> Void
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    var body: some View {
        Button(action: { if reading.isActive { stop() } else { check(false) } }) {
            HStack(spacing: 5) {
                if let date = reading.time, !reading.isActive { Text(PanelTime.ago(date, now: now)).monospacedDigit() }
                if reading.isActive && (reduceMotion || !visible) {
                    Image(systemName: "stop.fill").font(.system(size: 10)).frame(width: 13, height: 13)
                } else if reading.isActive {
                    SpinningArrow()
                } else { PanelIcon(.redo, size: 13) }
            }
            .panelFont()
            .frame(minHeight: 24).padding(.horizontal, 5)
        }
        .buttonStyle(FlatControl())
        .help(reading.isActive ? SharedCopy.t("workspace.panel.stopCheck") : SharedCopy.t("workspace.panel.shortcut"))
        .accessibilityLabel(reading.isActive ? SharedCopy.t("workspace.panel.stopCheck") : SharedCopy.t("action.check"))
        .accessibilityValue(reading.time.map { PanelTime.clock($0) } ?? "")
        .accessibilityIdentifier("panel.check")
        .contextMenu {
            if !reading.isActive {
                Button(SharedCopy.t("workspace.panel.check")) { check(false) }
                Button(SharedCopy.t("workspace.panel.fullCheck")) { check(true) }
            }
        }
    }
}

private struct SpinningArrow: View {
    @State private var turning = false
    var body: some View {
        PanelIcon(.redo, size: 13)
            .rotationEffect(.degrees(turning ? 360 : 0))
            .onAppear { withAnimation(.linear(duration: 0.9).repeatForever(autoreverses: false)) { turning = true } }
    }
}

/// SwiftUI can request focus before the AppKit window has attached its field.
/// Scope the request to this one editor, and consume it once per user action.
struct PanelTextInput: NSViewRepresentable {
    @ScaledMetric(relativeTo: .body) private var scale: CGFloat = 1
    @Binding var text: String
    let prompt: String
    let label: String
    let identifier: String
    var revision = 0
    var rounded = false

    final class Input: NSTextField, NSTextFieldDelegate {
        var binding: Binding<String>?
        var revision: Int?
        func controlTextDidChange(_ notification: Notification) {
            if (currentEditor() as? NSTextView)?.hasMarkedText() != true { binding?.wrappedValue = stringValue }
        }
        func controlTextDidEndEditing(_ notification: Notification) {
            if window != nil, superview != nil, binding?.wrappedValue != stringValue { binding?.wrappedValue = stringValue }
        }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            if window != nil { focus() }
        }
        func focus() {
            DispatchQueue.main.async { [weak self] in
                guard let self, let window, window.isKeyWindow, isEnabled, !isHiddenOrHasHiddenAncestor,
                      currentEditor() == nil else { return }
                window.makeFirstResponder(self)
            }
        }
    }
    static func dismantleNSView(_ field: Input, coordinator: Void) {
        field.delegate = nil
        field.binding = nil
    }
    func makeNSView(context: Context) -> Input {
        let field = Input()
        field.delegate = field
        field.isBordered = rounded
        field.isBezeled = rounded
        field.bezelStyle = .roundedBezel
        field.drawsBackground = rounded
        field.usesSingleLineMode = true
        field.lineBreakMode = .byTruncatingTail
        field.focusRingType = rounded ? .default : .none
        field.setContentCompressionResistancePriority(.defaultLow, for: .horizontal)
        field.setAccessibilityLabel(label)
        field.setAccessibilityIdentifier(identifier)
        return field
    }
    func updateNSView(_ field: Input, context: Context) {
        field.binding = $text
        field.isEnabled = context.environment.isEnabled
        let regular = context.environment.legibilityWeight == .bold || context.environment.colorSchemeContrast == .increased
        let font = NSFont.systemFont(ofSize: (rounded ? 12 : 13) * scale, weight: regular ? .regular : .light)
        if field.font != font || field.placeholderAttributedString?.string != prompt {
            field.font = font
            field.placeholderAttributedString = NSAttributedString(string: prompt, attributes: [
                .foregroundColor: NSColor(Color.panelFaint), .font: font
            ])
        }
        if field.stringValue != text, (field.currentEditor() as? NSTextView)?.hasMarkedText() != true {
            field.stringValue = text
        }
        if field.revision != revision {
            field.revision = revision
            if field.window != nil { field.focus() }
        }
    }
}

struct PanelDragRegion: NSViewRepresentable {
    weak var owner: PanelController?
    func makeNSView(context: Context) -> DragView { DragView() }
    func updateNSView(_ view: DragView, context: Context) { view.owner = owner }

    final class DragView: NSView {
        weak var owner: PanelController?
        override var mouseDownCanMoveWindow: Bool { false }
        override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
        override func mouseDown(with event: NSEvent) {
            guard let window, let owner else { return }
            if owner.session.detached {
                if event.clickCount > 1 { window.performZoom(nil) } else { window.performDrag(with: event) }
            } else { owner.beginPull(window.convertPoint(toScreen: event.locationInWindow)) }
        }
    }
}

/// An accessibility action can outlive a visible editor. Check its live viewport
/// before revealing anything and mask it as soon as it scrolls out of view.
private struct PasswordViewport: NSViewRepresentable {
    @MainActor final class Target {
        let id = UUID()
        weak var view: Marker?
    }

    final class Marker: NSView {
        weak var draft: AccountDraft?
        weak var target: Target?

        var permitsReveal: Bool {
            guard let window, window.isKeyWindow, window.isVisible, !window.isMiniaturized,
                  window.attachedSheet == nil, !isHiddenOrHasHiddenAncestor, !bounds.isEmpty else { return false }
            return visibleRect.contains(bounds.insetBy(dx: 0.5, dy: 0.5))
        }

        override func hitTest(_ point: NSPoint) -> NSView? { nil }

        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            let center = NotificationCenter.default
            center.removeObserver(self)
            guard let window else { return }
            center.addObserver(self, selector: #selector(checkVisibility), name: NSWindow.didResignKeyNotification, object: window)
            if let clip = enclosingScrollView?.contentView {
                clip.postsBoundsChangedNotifications = true
                center.addObserver(self, selector: #selector(checkVisibility), name: NSView.boundsDidChangeNotification, object: clip)
            }
        }

        @objc private func checkVisibility() {
            guard let target, target.view === self, draft?.revealOwner == target.id, !permitsReveal else { return }
            draft?.hidePassword(in: target.id)
        }
    }

    let target: Target
    let draft: AccountDraft

    func makeNSView(context: Context) -> Marker { Marker() }
    func updateNSView(_ view: Marker, context: Context) {
        target.view = view
        view.target = target
        view.draft = draft
    }
}

struct PasswordEntry: View {
    @Bindable var draft: AccountDraft
    var inline = false
    @State private var target = PasswordViewport.Target()
    @FocusState private var focus: Bool
    var body: some View {
        let revealed = draft.revealOwner == target.id
        HStack(spacing: 4) {
            Group {
                let label = SharedCopy.t("account.passwordLabel")
                let prompt = Text(label).foregroundColor(.panelFaint)
                if revealed { TextField(label, text: $draft.password, prompt: prompt) }
                else { SecureField(label, text: $draft.password, prompt: prompt) }
            }.textFieldStyle(.plain).panelFont(13).padding(.leading, inline ? 0 : 7)
                .focused($focus).accessibilityIdentifier("account.password")
            if !draft.password.isEmpty {
                SmallSymbol(symbol: revealed ? .hidden : .eye, title: revealed ? SharedCopy.t("action.hidePassword") : SharedCopy.t("action.showPassword"), height: 22) {
                    guard revealed == (draft.revealOwner == target.id), !draft.password.isEmpty else { return }
                    if revealed {
                        draft.hidePassword(in: target.id)
                    } else {
                        guard target.view?.permitsReveal == true else { return }
                        draft.revealPassword(in: target.id)
                    }
                    focus = true
                }
                .id(revealed)
                .accessibilityIdentifier("account.reveal")
            }
        }
        .frame(minHeight: 22)
        .background { if !inline { Color.clear.panelField(focused: focus, invalid: draft.failure != nil) } }
        .background { PasswordViewport(target: target, draft: draft).accessibilityHidden(true) }
        .onDisappear { draft.hidePassword(in: target.id) }
    }
}

struct AreaChoice: View {
    @Binding var selection: CampusArea
    var inline = false
    private func title(_ area: CampusArea) -> String {
        area == .automatic ? SharedCopy.t("workspace.panel.areaAuto") : area.title
    }
    var body: some View {
        PanelMenuButton(SharedCopy.t("workspace.panel.areaLabel"), .choice(title(selection), inline: inline),
                        options: PanelOption.choices(CampusArea.allCases, selected: selection, label: title) { selection = $0 })
        .fixedSize()
        .accessibilityIdentifier("account.area")
    }
}

private struct PanelAccountForm: View {
    @ObservedObject var session: PanelSession
    let purpose: AccountPurpose
    private var title: String {
        switch purpose {
        case .setup: return session.model.observedConnectionName.map { SharedCopy.f("workspace.panel.automaticHere", ["name": $0]) } ?? SharedCopy.t("workspace.panel.automaticDefault")
        case .correct: return SharedCopy.t("workspace.panel.updateAccount")
        case .login: return SharedCopy.t("action.login")
        }
    }
    var body: some View {
        @Bindable var draft = session.draft
        let model = session.model
        VStack(alignment: .leading, spacing: 9) {
            Text(title).panelFont(13, weight: .semibold).fixedSize(horizontal: false, vertical: true)
            VStack(spacing: 0) {
                PanelTextInput(text: $draft.account, prompt: SharedCopy.t("account.accountLabel"),
                               label: SharedCopy.t("account.accountLabel"), identifier: "account.user")
                    .frame(minHeight: 30)
                Color.panelHair.frame(height: 0.5)
                PasswordEntry(draft: draft, inline: true).frame(minHeight: 30)
                if session.showsLoginArea {
                    Color.panelHair.frame(height: 0.5)
                    HStack {
                        Text(SharedCopy.t("workspace.panel.areaLabel")).foregroundStyle(Color.panelMuted)
                        Spacer()
                        AreaChoice(selection: $draft.area, inline: true)
                    }.frame(minHeight: 30)
                }
            }
            .textFieldStyle(.plain)
            .panelFont(13).padding(.horizontal, 9)
            .panelField(radius: 7, invalid: draft.failure != nil)
            if let error = draft.failure {
                Text(error).panelFont(11).fixedSize(horizontal: false, vertical: true)
            }
            if draft.area == .dormitory {
                Text(SharedCopy.t("workspace.panel.insecure")).foregroundStyle(Color.panelMuted).panelFont(11)
                    .fixedSize(horizontal: false, vertical: true)
            }
            HStack(spacing: 7) {
                if purpose == .setup {
                    Text(SharedCopy.t("workspace.panel.keychain")).panelFont(11).foregroundStyle(Color.panelMuted)
                    Spacer(minLength: 0)
                    Button(SharedCopy.t("workspace.panel.later")) { session.hideForm() }.accessibilityIdentifier("account.later")
                    Button(SharedCopy.t("workspace.panel.enable")) { session.applyForm(login: false) }
                        .buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
                        .disabled(!draft.complete || !session.mayEdit)
                        .accessibilityIdentifier("account.enable")
                } else {
                    Button(SharedCopy.t("action.cancel")) { session.hideForm() }.accessibilityIdentifier("account.cancel")
                    Spacer(minLength: 0)
                    Button(SharedCopy.t("action.save")) { session.applyForm(login: false) }
                        .disabled(!draft.complete || !draft.dirty(model) || !session.mayEdit)
                        .accessibilityIdentifier("account.save")
                    Button(SharedCopy.t("workspace.panel.signIn")) { session.applyForm(login: true) }
                        .buttonStyle(PanelButtonStyle(prominent: true)).keyboardShortcut(.defaultAction)
                        .disabled(!draft.complete || !session.mayEdit || !model.networkAvailable)
                        .accessibilityIdentifier("account.login")
                }
            }
        }
        .buttonStyle(PanelButtonStyle())
        .padding(.horizontal, 16).padding(.top, 11).padding(.bottom, 13)
        .onChange(of: draft.account) { _, _ in draft.failure = nil }
        .onChange(of: draft.password) { _, _ in draft.failure = nil }
    }
}
#endif
