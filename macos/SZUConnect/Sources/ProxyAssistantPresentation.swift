import Foundation
import SwiftUI

/// These probes measure reachability only.
struct ProxyAssistantCheckPresentation {
    enum Result: String, CaseIterable {
        case reachable, tls, dns, timeout, network, cancelled, notRun, redirect, authentication, httpStatus, securityPolicy
        var textKey: String { "compat.result." + rawValue }
    }
    struct Row: Identifiable {
        let id: String
        let direct: Result
        let system: Result
        var titleKey: String { "compat.row." + id }
    }
    let rows: [Row]
    var hasSingleTimeout: Bool { rows.flatMap { [$0.direct, $0.system] }.filter { $0 == .timeout }.count == 1 }
    func adviceKey(for verdict: String) -> String {
        if hasSingleTimeout, rows[1].direct == .timeout, verdict == "loginLikelyNeeded" {
            return "proxyAssistant.singleTimeoutHint"
        }
        return "compat.verdict.\(verdict).detail"
    }
    init(campusDirect: String, campusSystem: String, publicDirect: String, publicSystem: String) {
        rows = [Row(id: "campus", direct: Result(rawValue: campusDirect) ?? .notRun,
                    system: Result(rawValue: campusSystem) ?? .notRun),
                Row(id: "public", direct: Result(rawValue: publicDirect) ?? .notRun,
                    system: Result(rawValue: publicSystem) ?? .notRun)]
    }
}

#if os(macOS)
/// Keep row titles on one line and wrap the results.
struct ProxyAssistantCheckTable: View {
    let results: ProxyAssistantCheckPresentation
    var body: some View {
        Grid(alignment: .leading, horizontalSpacing: SharedTokens.spaceS, verticalSpacing: SharedTokens.spaceS) {
            GridRow(alignment: .top) {
                Color.clear.frame(width: 1, height: 1).accessibilityHidden(true)
                resultText(SharedCopy.t("compat.column.direct"), heading: true)
                resultText(SharedCopy.t("compat.column.system"), heading: true)
            }
            ForEach(results.rows) { row in
                GridRow(alignment: .top) {
                    Self.rowTitle(row.titleKey)
                    resultText(SharedCopy.t(row.direct.textKey))
                    resultText(SharedCopy.t(row.system.textKey))
                }
            }
        }
        .padding(.vertical, 8)
        .frame(maxWidth: .infinity, alignment: .leading)
        .overlay(alignment: .top) { Color.panelHair.frame(height: 0.5) }
        .accessibilityIdentifier("proxyAssistant.test.results")
    }
    static func rowTitle(_ key: String) -> some View {
        Text(SharedCopy.t(key)).panelFont()
            .fixedSize(horizontal: true, vertical: false)
    }
    private func resultText(_ text: String, heading: Bool = false) -> some View {
        Text(text).panelFont(heading ? 11 : 12)
            .foregroundStyle(heading ? Color.panelMuted : Color.panelInk)
            .frame(minWidth: 0, maxWidth: .infinity, alignment: .leading)
            .fixedSize(horizontal: false, vertical: true)
    }
}

struct ProxyRuleLine: View {
    let line: String
    let title: String
    let key: String
    let copied: Bool
    let copy: () -> Void

    var body: some View {
        HStack(spacing: 4) {
            Text(verbatim: line).font(.system(size: 11, design: .monospaced)).textSelection(.enabled)
                .fixedSize(horizontal: false, vertical: true)
            Spacer(minLength: 2)
            SmallSymbol(symbol: copied ? .check : .copy, title: title, size: 11, height: 20, action: copy)
                .accessibilityIdentifier("proxyAssistant.copy." + key)
        }
    }
}
#endif
