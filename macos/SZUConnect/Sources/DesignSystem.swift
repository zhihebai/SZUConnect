import SwiftUI
#if os(macOS)
import AppKit
#else
import UIKit
#endif

enum AppearancePreference: String, CaseIterable, Identifiable {
    case system, light, dark
    var id: String { rawValue }
    var colorScheme: ColorScheme? { self == .light ? .light : self == .dark ? .dark : nil }
    var title: String { SharedCopy.t("settings.appearance.\(rawValue)") }
}

extension View {
    @ViewBuilder
    func appAppearance(_ preference: AppearancePreference) -> some View {
        #if os(macOS)
        modifier(AppAppearanceModifier(preference: preference))
        #else
        preferredColorScheme(preference.colorScheme)
        #endif
    }
}

#if os(macOS)
private struct AppAppearanceModifier: ViewModifier {
    let preference: AppearancePreference
    @StateObject private var applicationAppearance = ApplicationAppearanceObserver()

    func body(content: Content) -> some View {
        // Native alerts follow NSApp. SwiftUI sheets also need the resolved color scheme.
        content.preferredColorScheme(preference.colorScheme ?? applicationAppearance.colorScheme)
            .onChange(of: preference, initial: true) { _, value in
                applicationAppearance.apply(value)
            }
    }
}

@MainActor
private final class ApplicationAppearanceObserver: ObservableObject {
    @Published private(set) var colorScheme: ColorScheme
    private var observation: NSKeyValueObservation?

    init() {
        let application = NSApplication.shared
        colorScheme = Self.resolve(application.effectiveAppearance)
        observation = application.observe(\.effectiveAppearance, options: [.new]) { [weak self] _, _ in
            Task { @MainActor [weak self] in
                guard let self else { return }
                let scheme = Self.resolve(NSApplication.shared.effectiveAppearance)
                if colorScheme != scheme { colorScheme = scheme }
            }
        }
    }

    func apply(_ preference: AppearancePreference) {
        let name: NSAppearance.Name?
        switch preference {
        case .system: name = nil
        case .light: name = .aqua
        case .dark: name = .darkAqua
        }
        let application = NSApplication.shared
        if application.appearance?.name != name {
            application.appearance = name.flatMap { NSAppearance(named: $0) }
        }
        let scheme = Self.resolve(application.effectiveAppearance)
        if colorScheme != scheme { colorScheme = scheme }
    }

    private static func resolve(_ appearance: NSAppearance) -> ColorScheme {
        appearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua ? .dark : .light
    }
}
#endif

extension Color {
    static func token(_ name: String) -> Color {
        tokenColors[name] ?? .pink
    }

    // Cache dynamic colors so each window can resolve its own appearance.
    private static let tokenColors: [String: Color] = SharedTokens.colors.mapValues { pair in
        #if os(macOS)
        return Color(nsColor: NSColor(name: nil) { appearance in
            let dark = appearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
            let c = dark ? pair.dark : pair.light
            return NSColor(srgbRed: c.r, green: c.g, blue: c.b, alpha: c.a)
        })
        #else
        return Color(uiColor: UIColor { traits in
            let c = traits.userInterfaceStyle == .dark ? pair.dark : pair.light
            return UIColor(red: c.r, green: c.g, blue: c.b, alpha: c.a)
        })
        #endif
    }
    static func tone(_ tone: String) -> Color { .token(SharedTokens.tones[tone]?.foreground ?? "neutral") }
    static func toneSurface(_ tone: String) -> Color { .token(SharedTokens.tones[tone]?.surface ?? "neutralSurface") }
}

/// Draws a shared icon (absolute M/L/C/Z path on a 24-unit grid) as a round-capped stroke.
struct IconShape: Shape {
    let name: String
    func path(in rect: CGRect) -> Path {
        guard let elements = Self.unitElements[name] else { return Path() }
        var path = Path()
        let scale = min(rect.width, rect.height) / 24
        func point(_ p: CGPoint) -> CGPoint { CGPoint(x: rect.minX + p.x * scale, y: rect.minY + p.y * scale) }
        for element in elements {
            switch element {
            case .move(let p): path.move(to: point(p))
            case .line(let p): path.addLine(to: point(p))
            case .quadCurve(let end, let control): path.addQuadCurve(to: point(end), control: point(control))
            case .curve(let end, let c1, let c2): path.addCurve(to: point(end), control1: point(c1), control2: point(c2))
            case .closeSubpath: path.closeSubpath()
            }
        }
        return path
    }

    // Scale the original coordinates on each draw to avoid rounding a cached Path twice.
    private static let unitElements: [String: [Path.Element]] = SharedIcons.paths.mapValues(parse)

    private static func parse(_ data: String) -> [Path.Element] {
        var elements: [Path.Element] = []
        func point(_ x: Double, _ y: Double) -> CGPoint { CGPoint(x: x, y: y) }
        let tokens = data.replacingOccurrences(of: ",", with: " ").split(separator: " ")
        var index = 0
        var command: Character = "M"
        func next() -> Double {
            defer { index += 1 }
            return index < tokens.count ? Double(tokens[index]) ?? 0 : 0
        }
        while index < tokens.count {
            let token = tokens[index]
            if let first = token.first, first.isLetter {
                command = first
                if token.count > 1 {
                    // "M12" style: the number is glued to the command letter.
                    let number = Double(token.dropFirst()) ?? 0
                    index += 1
                    switch command {
                    case "M": elements.append(.move(to: point(number, next())))
                    case "L": elements.append(.line(to: point(number, next())))
                    case "C":
                        let c1 = point(number, next()), c2 = point(next(), next()), end = point(next(), next())
                        elements.append(.curve(to: end, control1: c1, control2: c2))
                    default: break
                    }
                    continue
                }
                index += 1
                if command == "Z" { elements.append(.closeSubpath) }
                continue
            }
            switch command {
            case "M": elements.append(.move(to: point(next(), next())))
            case "L": elements.append(.line(to: point(next(), next())))
            case "C":
                let c1 = point(next(), next()), c2 = point(next(), next()), end = point(next(), next())
                elements.append(.curve(to: end, control1: c1, control2: c2))
            default: index += 1
            }
        }
        return elements
    }
}

#if os(iOS)
enum AppFont {
    static var title: Font { .title2.weight(.semibold) }
    static var headline: Font { .headline }
    static var body: Font { .body }
    static var bodyStrong: Font { .body.weight(.semibold) }
    static var callout: Font { .callout }
    static var caption: Font { .callout }
}

struct AppIcon: View {
    let name: String
    var size: CGFloat = SharedTokens.sizeIconMedium
    var color: Color = .token("textSecondary")
    var body: some View {
        IconShape(name: name)
            .stroke(color, style: StrokeStyle(lineWidth: size * 1.75 / 24, lineCap: .round, lineJoin: .round))
            .frame(width: size, height: size)
            .accessibilityHidden(true)
    }
}

struct Card<Content: View>: View {
    let padding: CGFloat
    @ViewBuilder var content: Content
    var body: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) { content }
            .padding(padding)
            .frame(maxWidth: .infinity, alignment: .leading)
            .background(Color.token("surface"), in: RoundedRectangle(cornerRadius: SharedTokens.radiusLarge, style: .continuous))
            .overlay(RoundedRectangle(cornerRadius: SharedTokens.radiusLarge, style: .continuous).strokeBorder(Color.token("border")))
    }
}

struct SheetHeading: View {
    let title: String
    let identifier: String
    let close: () -> Void

    var body: some View {
        HStack(spacing: 10) {
            Text(title).font(.title3.weight(.semibold)).accessibilityAddTraits(.isHeader)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 0)
            Button(action: close) {
                Image(systemName: "xmark").font(.body.weight(.medium))
                    .frame(width: 30, height: 30).contentShape(Rectangle())
            }
            .buttonStyle(.plain).keyboardShortcut(.cancelAction)
            .accessibilityLabel(SharedCopy.t("action.close")).help(SharedCopy.t("action.close"))
            .accessibilityIdentifier(identifier)
        }
        .padding(.leading, 20).padding(.trailing, 12).padding(.vertical, 10)
    }
}

struct DisclosureHeader<Label: View>: View {
    @Binding var isExpanded: Bool
    @ViewBuilder var label: Label

    var body: some View {
        Button { isExpanded.toggle() } label: {
            HStack(spacing: SharedTokens.spaceS) {
                Image(systemName: isExpanded ? "chevron.down" : "chevron.right").font(.caption.weight(.bold))
                    .foregroundStyle(.secondary).frame(width: 12).accessibilityHidden(true)
                label
                Spacer(minLength: 0)
            }
            .frame(maxWidth: .infinity, minHeight: 36, alignment: .leading)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityValue(SharedCopy.t(isExpanded ? "disclosure.expanded" : "disclosure.collapsed"))
        .accessibilityAddTraits(isExpanded ? .isSelected : [])
    }
}

struct FullRowDisclosureStyle: DisclosureGroupStyle {
    func makeBody(configuration: Configuration) -> some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceS) {
            DisclosureHeader(isExpanded: configuration.$isExpanded) { configuration.label }
            if configuration.isExpanded {
                configuration.content
                    .frame(maxWidth: .infinity, alignment: .leading)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

enum AppButtonKind { case primary, secondary, plain }

struct ActionButton: View {
    let title: String
    var icon: String? = nil
    var kind: AppButtonKind = .secondary
    let action: () -> Void

    var body: some View {
        let button = Button(action: action) {
            HStack(spacing: 6) {
                if let icon { Image(systemName: systemSymbol(icon)).accessibilityHidden(true) }
                Text(title).fixedSize(horizontal: false, vertical: true)
            }
            .font(.body.weight(kind == .primary ? .semibold : .regular))
        }
        .controlSize(.large)
        switch kind {
        case .primary: button.buttonStyle(.borderedProminent)
        case .secondary: button.buttonStyle(.bordered)
        case .plain: button.inlineAction()
        }
    }

    private func systemSymbol(_ name: String) -> String {
        switch name {
        case "refresh": "arrow.clockwise"
        case "x": "xmark"
        case "user": "person"
        case "shield-check": "checkmark.shield"
        case "copy": "doc.on.doc"
        case "check": "checkmark"
        case "download": "square.and.arrow.down"
        case "sparkles": "book"
        case "help": "questionmark.circle"
        case "info": "info.circle"
        default: name
        }
    }
}

extension View {
    func inlineAction() -> some View {
        buttonStyle(.borderless).foregroundStyle(.tint)
    }
}

struct Banner: View {
    let tone: String
    let title: String
    var detail: String? = nil
    var body: some View {
        HStack(alignment: .top, spacing: SharedTokens.spaceM) {
            AppIcon(name: SharedTokens.tones[tone]?.icon ?? "info", size: 20, color: .tone(tone))
            VStack(alignment: .leading, spacing: SharedTokens.spaceXs) {
                Text(title).font(AppFont.bodyStrong).foregroundStyle(Color.token("textPrimary"))
                if let detail { Text(detail).font(AppFont.callout).foregroundStyle(Color.token("textSecondary")) }
            }
            Spacer(minLength: 0)
        }
        .padding(SharedTokens.spaceL)
        .background(Color.toneSurface(tone), in: RoundedRectangle(cornerRadius: SharedTokens.radiusMedium, style: .continuous))
        .accessibilityElement(children: .combine)
    }
}

struct SectionTitle: View {
    let text: String
    var body: some View {
        Text(text).font(AppFont.headline).foregroundStyle(Color.token("textPrimary"))
            .accessibilityAddTraits(.isHeader)
    }
}

struct PageScroll<Content: View>: View {
    var maxWidth: CGFloat = SharedTokens.sizeContentMaxWidth
    @ViewBuilder var content: Content
    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: SharedTokens.spaceL) {
                content
            }
            .frame(maxWidth: maxWidth, alignment: .leading)
            .padding(.horizontal, SharedTokens.spaceXl)
            .padding(.vertical, SharedTokens.spaceL)
            .frame(maxWidth: .infinity)
        }
        .background(Color.token("surface"))
    }
}

struct InfoButton: View {
    let topic: String
    @State private var shown = false
    var body: some View {
        Button { shown.toggle() } label: {
            AppIcon(name: "info", size: 16, color: .token("textSecondary"))
                .frame(width: 32, height: 32)
                .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel(SharedCopy.t("info.open") + " " + SharedCopy.t("info.\(topic).title"))
        .popover(isPresented: $shown, arrowEdge: .bottom) {
            InfoPopoverContent(topic: topic, close: { shown = false })
        }
    }
}

private struct InfoPopoverContent: View {
    let topic: String
    let close: () -> Void
    @State private var measuredBodyHeight: CGFloat = 0

    private var width: CGFloat {
        min(topic == "networkComparison" ? 360 : 320, max(240, UIScreen.main.bounds.width - 48))
    }

    private var bodyHeight: CGFloat {
        min(max(24, measuredBodyHeight), max(120, min(300, UIScreen.main.bounds.height - 220)))
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            Text(SharedCopy.t("info.\(topic).title"))
                .font(AppFont.headline)
                .fixedSize(horizontal: false, vertical: true)
                .padding(SharedTokens.spaceL)
            Divider()
            ScrollView {
                Text(SharedCopy.t("info.\(topic).body"))
                    .font(AppFont.callout)
                    .foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                    .textSelection(.enabled)
                    .frame(maxWidth: .infinity, alignment: .leading)
                    .padding(SharedTokens.spaceL)
                    .background {
                        GeometryReader { geometry in
                            Color.clear.preference(key: InfoBodyHeightKey.self, value: geometry.size.height)
                        }
                    }
                    .accessibilityIdentifier("info.\(topic).body")
            }
            .frame(height: bodyHeight)
            .onPreferenceChange(InfoBodyHeightKey.self) { height in
                if abs(measuredBodyHeight - height) > 0.5 { measuredBodyHeight = height }
            }
            Divider()
            HStack {
                Spacer()
                Button(SharedCopy.t("info.close"), action: close)
                    .keyboardShortcut(.cancelAction)
                    .accessibilityIdentifier("info.\(topic).close")
            }
            .padding(SharedTokens.spaceL)
        }
        .frame(width: width)
        .foregroundStyle(Color.token("textPrimary"))
        .background(Color.token("surface"))
    }
}

private struct InfoBodyHeightKey: PreferenceKey {
    static let defaultValue: CGFloat = 0
    static func reduce(value: inout CGFloat, nextValue: () -> CGFloat) { value = max(value, nextValue()) }
}

#endif

struct FlowLayout: Layout {
    var spacing: CGFloat = 8

    struct Cache {
        var ideal: [CGSize]
    }

    func makeCache(subviews: Subviews) -> Cache {
        Cache(ideal: subviews.map { $0.sizeThatFits(.unspecified) })
    }

    // Cache intrinsic sizes only. Window widths vary continuously during a drag.
    private func arrange(width: CGFloat, subviews: Subviews, cache: Cache,
                         placeIn bounds: CGRect? = nil) -> CGSize {
        var start = 0
        var x: CGFloat = 0, y: CGFloat = 0, rowHeight: CGFloat = 0, widest: CGFloat = 0
        func finishRow(_ end: Int) {
            guard let bounds else { return }
            var left = bounds.minX
            for index in start..<end {
                let ideal = cache.ideal[index]
                let proposed = min(width, ideal.width)
                subviews[index].place(at: CGPoint(x: left, y: bounds.minY + y + rowHeight / 2),
                                      anchor: .leading, proposal: ProposedViewSize(width: proposed, height: nil))
                left += proposed + spacing
            }
        }
        for index in subviews.indices {
            let ideal = cache.ideal[index]
            if index > start && x + spacing + ideal.width > width {
                finishRow(index)
                y += rowHeight + spacing
                start = index
                x = 0
                rowHeight = 0
            }
            let height = ideal.width > width
                ? subviews[index].sizeThatFits(.init(width: width, height: nil)).height : ideal.height
            x += (index > start ? spacing : 0) + min(width, ideal.width)
            rowHeight = max(rowHeight, height)
            widest = max(widest, x)
        }
        finishRow(subviews.count)
        return CGSize(width: widest, height: y + rowHeight)
    }

    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout Cache) -> CGSize {
        arrange(width: max(0, proposal.width ?? .infinity), subviews: subviews, cache: cache)
    }
    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout Cache) {
        _ = arrange(width: bounds.width, subviews: subviews, cache: cache, placeIn: bounds)
    }
}

enum Clipboard {
    static func copy(_ text: String) {
        #if os(macOS)
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(text, forType: .string)
        #else
        UIPasteboard.general.string = text
        #endif
    }
}

enum OfficialLinks {
    static let official: [(key: String, url: String)] = [
        ("nc", "https://www1.szu.edu.cn/nc/"), ("download", "https://www1.szu.edu.cn/nc/view.asp?id=64"),
        ("contact", "https://www1.szu.edu.cn/nc/view.asp?id=177"), ("identity", "https://www1.szu.edu.cn/v.asp?id=191"),
        ("activation", "https://authserver.szu.edu.cn/retrieve-password/accountActivation/index.html"),
        ("forgot", "https://authserver.szu.edu.cn/retrieve-password/retrievePassword/index.html"),
        ("self", "https://self.szu.edu.cn/self/nav_login"), ("teachingGuide", "https://www1.szu.edu.cn/nc/view.asp?id=641"),
        ("library", "https://www.lib.szu.edu.cn/space-and-facilities/wlan"), ("dormAccount", "https://www1.szu.edu.cn/nc/view.asp?id=249"),
        ("dormFAQ", "https://www1.szu.edu.cn/nc/view.asp?id=241"),
    ]
    static func url(_ key: String) -> URL? { official.first { $0.key == key }.flatMap { URL(string: $0.url) } }
}
