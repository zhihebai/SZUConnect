#if os(macOS)
import SwiftUI
import AppKit

extension View {
    func panelFont(_ size: CGFloat = 12, weight: Font.Weight = .regular) -> some View {
        modifier(PanelFont(size: size, weight: weight))
    }

    func panelField(radius: CGFloat = 5, focused: Bool = false, invalid: Bool = false) -> some View {
        modifier(PanelField(radius: radius, focused: focused, invalid: invalid))
    }

    func panelSwitch<Value: Equatable>(trigger: Value) -> some View {
        modifier(PanelSwitch(trigger: trigger))
    }

    func panelFade(_ duration: Double = 0.24, from initialOpacity: Double = 0) -> some View {
        modifier(PanelFade(duration: duration, initialOpacity: initialOpacity))
    }
}

private struct PanelFont: ViewModifier {
    let size: CGFloat
    let weight: Font.Weight
    @ScaledMetric(relativeTo: .body) private var scale: CGFloat = 1
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.legibilityWeight) private var legibility
    @Environment(\.dynamicTypeSize) private var type

    // Keep the requested weight when bold text or increased contrast is enabled.
    private var face: Font.Weight {
        if contrast == .increased || legibility == .bold || type.isAccessibilitySize { return weight }
        switch weight {
        case .semibold: return .medium
        case .medium: return .regular
        case .regular: return .light
        default: return weight
        }
    }
    func body(content: Content) -> some View {
        content.font(.system(size: size * scale, weight: face))
            .tracking(size >= 18 ? 0.8 * scale : 0)
    }
}

/// Change the active content immediately. A second selection during the fade
/// continues from the current opacity without flashing the page background.
private struct PanelSwitch<Value: Equatable>: ViewModifier {
    let trigger: Value
    @Environment(\.accessibilityReduceMotion) private var reduce

    func body(content: Content) -> some View {
        content.keyframeAnimator(initialValue: 1.0, trigger: reduce ? nil : trigger) { [reduce] view, opacity in
            view.opacity(reduce ? 1 : opacity)
        } keyframes: { opacity in
            MoveKeyframe(opacity < 1 ? opacity : 0.32)
            LinearKeyframe(1.0, duration: 0.24, timingCurve: .easeOut)
        }
    }
}

private struct PanelFade: ViewModifier {
    let duration: Double
    let initialOpacity: Double
    @Environment(\.accessibilityReduceMotion) private var reduce
    @State private var shown = false

    func body(content: Content) -> some View {
        content
            .opacity(reduce || shown ? 1 : initialOpacity)
            .onAppear {
                guard !shown else { return }
                withAnimation(reduce ? nil : .easeOut(duration: duration)) { shown = true }
            }
    }
}

enum PanelEase {
    static func move(_ duration: Double) -> Animation { animation(.move, duration: duration) }
    static func resize(_ duration: Double) -> Animation { animation(.resize, duration: duration) }

    private static func animation(_ timing: PanelCurve, duration: Double) -> Animation {
        return .timingCurve(timing.x1, timing.y1, timing.x2, timing.y2, duration: duration)
    }
}

extension Color {
    static let panelInk = Color.token("panelInk")
    static let panelMuted = panelTone("panelSecondary", high: "panelHighSecondary")
    static let panelFaint = panelTone("panelTertiary", high: "panelHighTertiary")
    static let panelHair = panelTone("panelHair", high: "panelHighHair")

    private static func panelTone(_ name: String, high: String) -> Color {
        guard let regular = SharedTokens.colors[name], let increased = SharedTokens.colors[high] else { return .token(name) }
        return Color(nsColor: NSColor(name: nil) { appearance in
            let style = appearance.bestMatch(from: [.aqua, .darkAqua, .accessibilityHighContrastAqua, .accessibilityHighContrastDarkAqua])
            let pair = style == .accessibilityHighContrastAqua || style == .accessibilityHighContrastDarkAqua ? increased : regular
            let c = style == .darkAqua || style == .accessibilityHighContrastDarkAqua ? pair.dark : pair.light
            return NSColor(srgbRed: c.r, green: c.g, blue: c.b, alpha: c.a)
        })
    }
    static let panelFill = Color.token("panelFill")
    static let panelStrong = Color.token("panelFillStrong")
}

struct PanelPalette: DynamicProperty {
    @Environment(\.colorScheme) private var scheme
    @Environment(\.colorSchemeContrast) private var contrast
    @Environment(\.accessibilityReduceTransparency) private var opaque
    var dark: Bool { scheme == .dark }
    var high: Bool { contrast == .increased }
    var surface: Color { .token(opaque || high ? "panelSolid" : "panelGlass") }

    var floatingSurface: Color {
        if opaque || high { return .token("panelSolid") }
        #if compiler(>=6.2)
        if #available(macOS 26.0, *) { return surface.opacity(dark ? 0.52 : 0.48) }
        #endif
        return surface.opacity(0.42)
    }

    // Preserve the user's accent, including graphite. Only the standard blue
    // needs a darker surface for a white action title.
    private var blue: Bool {
        guard let c = NSColor.controlAccentColor.usingColorSpace(.sRGB) else { return false }
        return c.saturationComponent >= 0.45 && (0.55...0.64).contains(c.hueComponent)
    }
    var accent: Color { blue && !high ? .token("panelBlue") : .accentColor }
    var accentText: Color { blue && !high ? .token("panelBlueText") : .accentColor }
    var pressedAccent: Color {
        if blue && !high { return .token("panelBlueDown") }
        let accent = NSColor.controlAccentColor
        return Color(nsColor: accent.blended(withFraction: 0.16, of: .black) ?? accent)
    }
}

enum PanelGlyph: String {
    case more, redo, close, check, down, right, arrows, search, share, eye
    case hidden = "eye-hidden"
    case plus, minus, copy, key, wave, gear, external

    var name: String { "panel-" + rawValue }
    var weight: CGFloat {
        switch self {
        case .check: 2.2
        case .down, .right: 2
        case .gear, .key, .wave: 1.05
        case .arrows: 1.6
        default: 1.4
        }
    }
}

struct PanelIcon: View {
    let icon: PanelGlyph
    let size: CGFloat
    let stroke: CGFloat?
    init(_ icon: PanelGlyph, size: CGFloat = 14, stroke: CGFloat? = nil) {
        self.icon = icon
        self.size = size
        self.stroke = stroke
    }
    var body: some View {
        let shape = IconShape(name: icon.name)
        Group {
            if icon == .more { shape.fill() }
            else { shape.stroke(style: StrokeStyle(lineWidth: (stroke ?? icon.weight) * size / 14, lineCap: .round, lineJoin: .round)) }
        }
        .frame(width: size, height: size)
        .accessibilityHidden(true)
    }
}

struct FlatControl: ButtonStyle {
    @Environment(\.isEnabled) private var enabled
    var selected = false
    var radius: CGFloat = 6
    func makeBody(configuration: Configuration) -> some View {
        Face(configuration: configuration, selected: selected, radius: radius, enabled: enabled)
    }
    fileprivate struct Face: View {
        let configuration: ButtonStyle.Configuration
        let selected: Bool
        let radius: CGFloat
        let enabled: Bool
        @Environment(\.accessibilityReduceMotion) private var reduce
        @State private var hover = false
        var body: some View {
            let over = enabled && (hover || selected)
            configuration.label
                .foregroundStyle(over ? Color.panelInk : Color.panelMuted)
                .background(configuration.isPressed ? Color.panelStrong : over ? Color.panelFill : .clear,
                            in: RoundedRectangle(cornerRadius: radius))
                .contentShape(Rectangle())
                .opacity(enabled ? 1 : 0.4)
                .animation(reduce || configuration.isPressed ? nil : .easeOut(duration: 0.12), value: over)
                .animation(reduce || configuration.isPressed ? nil : .easeOut(duration: 0.12), value: configuration.isPressed)
                .onHover { hover = $0 }
        }
    }
}

struct SmallSymbol: View {
    let symbol: PanelGlyph
    let title: String
    var size: CGFloat = 14
    var height: CGFloat = 24
    var action: () -> Void

    var body: some View {
        Button(action: action) {
            PanelIcon(symbol, size: size).frame(width: 24, height: height)
        }
        .buttonStyle(FlatControl())
        .accessibilityLabel(title).help(title)
    }
}

private struct ControlFace: ViewModifier {
    var prominent = false
    var destructive = false
    var pressed: Bool
    @Environment(\.isEnabled) private var enabled
    @Environment(\.accessibilityReduceMotion) private var reduce
    private var palette = PanelPalette()

    func body(content: Content) -> some View {
        let colored = prominent || destructive
        let fill: Color = destructive ? .token("panelDanger") : prominent
            ? (pressed ? palette.pressedAccent : palette.accent) : .token("panelButton")
        let shape = RoundedRectangle(cornerRadius: 6, style: .circular)
        content
            .contentShape(Rectangle())
            .foregroundStyle(colored ? Color.white : .panelInk)
            .background {
                shape.fill(fill)
                    .overlay {
                        if !colored && !palette.dark || palette.high {
                            shape.stroke(.primary.opacity(palette.high ? 0.55 : 0.17), lineWidth: 0.5)
                        }
                        if colored || palette.dark {
                            shape.strokeBorder(Color.white.opacity(colored ? (palette.dark ? 0.22 : 0.3) : 0.17), lineWidth: 0.5)
                                .mask(alignment: .top) { Rectangle().frame(height: 2) }
                        }
                    }
                    .shadow(color: .black.opacity(palette.dark ? 0.45 : colored ? 0.28 : 0.2),
                            radius: palette.dark ? 0.5 : 0.75, y: 0.5)
                    .brightness(pressed && !prominent ? (palette.dark ? 0.08 : -0.1) : 0)
                    .animation(reduce || pressed ? nil : .easeOut(duration: 0.12), value: pressed)
            }
            .opacity(enabled ? 1 : 0.42)
    }
}

/// Changing feedback should not move the neighboring action under the pointer.
struct PanelCopyLabel: View {
    let title: String
    let copied: Bool
    @Environment(\.accessibilityReduceMotion) private var reduce

    var body: some View {
        let confirmation = SharedCopy.t("workspace.panel.copied")
        ZStack {
            Text(title).opacity(copied ? 0 : 1)
            Text(confirmation).opacity(copied ? 1 : 0)
        }
        .accessibilityElement(children: .ignore)
        .accessibilityLabel(title)
        .accessibilityValue(copied ? confirmation : "")
        .animation(reduce ? nil : .easeOut(duration: 0.2), value: copied)
    }
}

struct PanelButtonStyle: ButtonStyle {
    var prominent = false
    var large = false
    func makeBody(configuration: Configuration) -> some View {
        configuration.label
            .panelFont(large ? 13 : 12, weight: .medium)
            .multilineTextAlignment(.center)
            .padding(.horizontal, 11).padding(.vertical, 1)
            .frame(minHeight: large ? 26 : 22)
            .modifier(ControlFace(prominent: prominent, destructive: configuration.role == .destructive, pressed: configuration.isPressed))
    }
}

private struct PanelField: ViewModifier {
    let radius: CGFloat
    let focused: Bool
    let invalid: Bool
    private var palette = PanelPalette()
    @Environment(\.isFocused) private var isFocused
    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: radius, style: .circular)
        content
            .background(shape.fill(Color.token("panelField")))
            .overlay {
                shape.stroke(invalid ? Color.token("panelRed") : palette.high ? .panelMuted : .token("panelFieldEdge"),
                             lineWidth: invalid || palette.high ? 1 : 0.5)
                    .allowsHitTesting(false)
                if focused || isFocused {
                    shape.inset(by: -1.5).stroke(palette.accent.opacity(0.45), lineWidth: 3).allowsHitTesting(false)
                }
            }
    }
}

struct PanelTextFieldStyle: TextFieldStyle {
    func _body(configuration: TextField<Self._Label>) -> some View {
        configuration.textFieldStyle(.plain)
            .panelFont(13)
            .padding(.horizontal, 7)
            .padding(.vertical, 2)
            .frame(minHeight: 22)
            .panelField()
    }
}

/// Presentation only. Toggle continues to own the binding, keyboard and AX value.
struct PanelToggle: ToggleStyle {
    enum Look { case checkbox, track, radio }
    var look: Look = .checkbox
    var compact = false
    @Environment(\.isEnabled) private var enabled

    func makeBody(configuration: Configuration) -> some View {
        Button {
            if look != .radio || !configuration.isOn { configuration.isOn.toggle() }
        } label: {
            HStack(alignment: .firstTextBaseline, spacing: look == .track ? 7 : 6) {
                if look != .track {
                    Color.clear.frame(width: compact ? 12 : 14, height: 1)
                }
                configuration.label
            }
            .frame(minHeight: look == .track ? 22 : compact ? 16 : 18)
        }
        .buttonStyle(MarkStyle(look: look, on: configuration.isOn, compact: compact, enabled: enabled))
        .accessibilityRepresentation {
            if look == .track {
                Toggle(isOn: configuration.$isOn) { configuration.label }.toggleStyle(.switch)
            } else {
                Toggle(isOn: configuration.$isOn) { configuration.label }.toggleStyle(.checkbox)
            }
        }
    }

    private struct MarkStyle: ButtonStyle {
        let look: Look
        let on: Bool
        let compact: Bool
        let enabled: Bool
        private var palette = PanelPalette()
        @Environment(\.accessibilityReduceMotion) private var reduce
        func makeBody(configuration: Configuration) -> some View {
            let side: CGFloat = compact ? 12 : 14
            let pressed = configuration.isPressed
            HStack(spacing: 7) {
                if look == .track {
                    Capsule().fill(on ? palette.accent : .token("panelTrack"))
                        .animation(reduce ? nil : .easeInOut(duration: 0.2), value: on)
                        .overlay {
                            Capsule().fill(.white)
                                .shadow(color: .black.opacity(0.3), radius: 1, y: 0.5)
                                .frame(width: pressed ? 16 : 13, height: 13)
                                .animation(reduce ? nil : .easeOut(duration: 0.16), value: pressed)
                                .offset(x: (on ? 1 : -1) * (pressed ? 4 : 5.5))
                                .animation(reduce ? nil : PanelEase.move(0.26), value: on)
                                .animation(reduce ? nil : .easeOut(duration: 0.16), value: pressed)
                        }
                        .frame(width: 26, height: 15)
                }
                configuration.label
                    .panelFont(look == .track ? 12 : compact ? 11 : 13)
                    .foregroundStyle(Color.panelInk)
                    .overlay(alignment: .topLeading) {
                        if look != .track {
                            let shape = RoundedRectangle(cornerRadius: look == .radio ? side / 2 : 4, style: .circular)
                            shape.fill(on ? palette.accent : .token("panelField"))
                                .overlay {
                                    if !on { shape.strokeBorder(palette.high ? Color.panelMuted : .panelFaint, lineWidth: 0.75) }
                                    else if look == .radio { Circle().fill(.white).frame(width: 5, height: 5) }
                                    else { PanelIcon(.check, size: 10).foregroundStyle(.white) }
                                }
                                .shadow(color: .black.opacity(on ? 0.2 : 0), radius: 0.75, y: 0.5)
                                .animation(reduce ? nil : .easeOut(duration: 0.12), value: on)
                                .opacity(pressed ? 0.78 : 1)
                                .frame(width: side, height: side)
                                .padding(.top, 2)
                        }
                    }
            }
            .opacity(enabled ? 1 : 0.45)
            .contentShape(Rectangle())
        }
    }
}

struct PanelOption {
    let title: String
    let checked: Bool
    let enabled: Bool
    let perform: () -> Void

    init(_ title: String, checked: Bool = false, enabled: Bool = true, perform: @escaping () -> Void) {
        self.title = title
        self.checked = checked
        self.enabled = enabled
        self.perform = perform
    }
    static func choices<Value: Equatable>(_ values: [Value], selected: Value, label: (Value) -> String,
                                           select: @escaping (Value) -> Void) -> [Self] {
        values.map { value in Self(label(value), checked: value == selected) { select(value) } }
    }
}

@MainActor
final class PanelChoiceMenu: NSMenu {
    private(set) static var tracking = false
    private let options: [PanelOption]

    init(_ options: [PanelOption]) {
        self.options = options
        super.init(title: "")
        autoenablesItems = false
        minimumWidth = 168
        for (i, option) in options.enumerated() {
            let item = NSMenuItem(title: option.title, action: #selector(choose(_:)), keyEquivalent: "")
            item.target = self
            item.tag = i
            item.state = option.checked ? .on : .off
            item.isEnabled = option.enabled
            addItem(item)
        }
    }
    @available(*, unavailable)
    required init(coder: NSCoder) { fatalError() }

    @objc private func choose(_ sender: NSMenuItem) {
        guard options.indices.contains(sender.tag), sender.isEnabled else { return }
        options[sender.tag].perform()
    }
    func show(from anchor: NSView, popUp: Bool) {
        guard anchor.window != nil, !Self.tracking else { return }
        Self.tracking = true
        defer { Self.tracking = false }
        let selected = popUp ? items.first(where: { $0.state == .on }) : nil
        let bounds = anchor.bounds
        let top = anchor.isFlipped ? bounds.minY : bounds.maxY
        let bottom = anchor.isFlipped ? bounds.maxY + 3 : bounds.minY - 3
        self.popUp(positioning: selected, at: NSPoint(x: selected == nil ? 0 : -13,
                                                    y: selected == nil ? bottom : top), in: anchor)
    }
}

private struct MenuAnchor: NSViewRepresentable {
    final class Reference {
        weak var view: NSView?
    }
    let reference: Reference
    func makeNSView(context: Context) -> NSView {
        let v = NSView()
        reference.view = v
        v.setAccessibilityElement(false)
        return v
    }
    func updateNSView(_ view: NSView, context: Context) {}
}

struct PanelMenuButton: View {
    enum Face {
        case filter(String)
        case icon(PanelGlyph, height: CGFloat = 24)
        case choice(String, inline: Bool = false)
    }
    let label: String
    let face: Face
    let options: [PanelOption]
    @State private var anchor = MenuAnchor.Reference()

    init(_ label: String, _ face: Face, options: [PanelOption]) {
        self.label = label
        self.face = face
        self.options = options
    }

    var body: some View {
        Button(action: present) {
            Group {
                switch face {
                case .filter(let title):
                    HStack(spacing: 4) {
                        Text(title).panelFont(11, weight: .semibold)
                        PanelIcon(.down, size: 8)
                    }
                    .padding(.horizontal, 6).frame(minHeight: 22)
                case .icon(let glyph, let height):
                    PanelIcon(glyph, stroke: 1.4).frame(width: 24, height: height)
                case .choice(let title, let inline):
                    HStack(spacing: 8) {
                        Text(title).lineLimit(1).truncationMode(.middle)
                        PanelIcon(.arrows, size: 9).foregroundStyle(Color.panelMuted)
                    }
                    .panelFont(13)
                    .padding(.leading, 9).padding(.trailing, inline ? 8 : 5)
                    .padding(.vertical, 1).frame(minHeight: 22)
                }
            }
            .background(MenuAnchor(reference: anchor).allowsHitTesting(false))
        }
        .buttonStyle(MenuStyle(face: face))
        .accessibilityLabel(label)
        .accessibilityValue(options.first(where: \.checked)?.title ?? "")
        .accessibilityAction(.showMenu) { present() }
        .onKeyPress(keys: [.downArrow, .upArrow]) { _ in present(); return .handled }
        .help(label)
    }
    private func present() {
        guard let view = anchor.view else { return }
        let popup = if case .choice = face { true } else { false }
        PanelChoiceMenu(options).show(from: view, popUp: popup)
    }
    private struct MenuStyle: ButtonStyle {
        let face: Face
        @Environment(\.isEnabled) private var enabled
        func makeBody(configuration: Configuration) -> some View {
            if case .choice(_, false) = face {
                configuration.label.modifier(ControlFace(pressed: configuration.isPressed))
            } else {
                FlatControl.Face(configuration: configuration, selected: false, radius: 5, enabled: enabled)
            }
        }
    }
}
#endif
