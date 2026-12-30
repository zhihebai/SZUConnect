import AppKit
import SwiftUI

@main @MainActor
struct ProxyAssistantPresentationTests {
    static func main() {
        setbuf(stdout, nil)
        var count = 0
        func check(_ value: Bool, _ message: String) {
            guard value else { fatalError(message) }; count += 1; print("PASS: " + message)
        }
        let mixed = ProxyAssistantCheckPresentation(campusDirect: "reachable", campusSystem: "tls",
            publicDirect: "timeout", publicSystem: "notRun")
        check(mixed.rows.count == 2 && mixed.rows.map(\.id) == ["campus", "public"], "Two fixed targets retain their table order")
        check(mixed.rows[0].direct == .reachable && mixed.rows[0].system == .tls,
              "Campus direct and system responses remain distinct actual outcomes")
        check(mixed.rows[1].direct == .timeout && mixed.rows[1].system == .notRun,
              "Public timeout and untested system path are not promoted to success")
        check(mixed.hasSingleTimeout, "A single timeout permits the browser comparison suggestion")
        check(mixed.adviceKey(for: "loginLikelyNeeded") == "proxyAssistant.singleTimeoutHint",
              "One public timeout offers a browser check instead of guessing the session state")
        check(mixed.adviceKey(for: "cancelled") == "compat.verdict.cancelled.detail",
              "A cancelled result keeps its own advice")
        let twoTimeouts = ProxyAssistantCheckPresentation(campusDirect: "timeout", campusSystem: "reachable",
            publicDirect: "timeout", publicSystem: "reachable")
        check(twoTimeouts.adviceKey(for: "campusBlockedByTunnel") == "compat.verdict.campusBlockedByTunnel.detail",
              "The direct route recommendation remains visible")
        check(!twoTimeouts.hasSingleTimeout, "Several timeouts are not described as a single failed item")
        let cancelled = ProxyAssistantCheckPresentation(campusDirect: "cancelled", campusSystem: "notRun",
            publicDirect: "notRun", publicSystem: "notRun")
        check(cancelled.rows[0].direct == .cancelled && !cancelled.hasSingleTimeout,
              "Cancellation keeps its actual token without inventing timeout advice")
        for result in ProxyAssistantCheckPresentation.Result.allCases {
            let value = ProxyAssistantCheckPresentation(campusDirect: result.rawValue, campusSystem: result.rawValue,
                publicDirect: result.rawValue, publicSystem: result.rawValue)
            check(value.rows.allSatisfy { $0.direct == result && $0.system == result },
                  "All table cells preserve reviewed state " + result.rawValue)
        }
        let unknown = ProxyAssistantCheckPresentation(campusDirect: "unreviewed fixture", campusSystem: "",
            publicDirect: "fixture-private-state", publicSystem: "reachable")
        check(unknown.rows[0].direct == .notRun && unknown.rows[0].system == .notRun
              && unknown.rows[1].direct == .notRun && unknown.rows[1].system == .reachable,
              "Unreviewed states cannot leak into text keys or turn into positive results")
        for client in ["verge", "v2rayn", "party", "generic"] {
            let title = SharedCopy.t("proxyAssistant.format." + client)
            let menu = PanelMenuButton(SharedCopy.t("workspace.panel.client"), .choice(title), options: [])
            let size = NSHostingView(rootView: menu.fixedSize()).fittingSize
            check(size.width > 0 && size.width <= 240 && size.height > 0, "Client menu fits: " + client)
        }
        let target = "IP-CIDR,192.0.2.42/32,DIRECT,no-resolve"
        for width: CGFloat in [180, 380] {
            let sizes = [false, true].map { copied in
                NSHostingView(rootView: ProxyRuleLine(line: target, title: "复制网段", key: "fixture",
                    copied: copied, copy: {}).frame(width: width)).fittingSize
            }
            check(sizes[0] == sizes[1] && sizes[0].height > 0, "Copy feedback keeps the row size at \(width)")
            check(sizes[0].width == width, "The address row fits the panel at \(width)")
        }
        let labels = [false, true].map { copied in
            NSHostingView(rootView: PanelCopyLabel(title: SharedCopy.t("workspace.panel.copyRules"),
                                                   copied: copied)).fittingSize
        }
        check(labels[0] == labels[1] && labels[0].width > 0, "The footer stays still when copying rules")
        let longResults = ProxyAssistantCheckPresentation(campusDirect: "securityPolicy", campusSystem: "redirect",
            publicDirect: "authentication", publicSystem: "httpStatus")
        for width: CGFloat in [380, 440, 500] {
            let table = NSHostingController(rootView: ProxyAssistantCheckTable(results: longResults))
            let fitting = table.sizeThatFits(in: NSSize(width: width, height: CGFloat.greatestFiniteMagnitude))
            check(fitting.width.isFinite && fitting.height.isFinite && fitting.height > 0 && fitting.width <= width + 0.5,
                  "Actual assistant result table fits width \(width) without a horizontal expansion")
        }
        for key in ["compat.row.campus", "compat.row.public"] {
            let title = NSHostingController(rootView: ProxyAssistantCheckTable.rowTitle(key))
            let natural = title.sizeThatFits(in: NSSize(width: 1_000, height: CGFloat.greatestFiniteMagnitude))
            let constrained = title.sizeThatFits(in: NSSize(width: 1, height: CGFloat.greatestFiniteMagnitude))
            check(abs(natural.height - constrained.height) < 0.5 && abs(natural.width - constrained.width) < 0.5,
                  "Actual row title retains one intrinsic line rather than one character per line: " + key)
            let text = SharedCopy.t(key) as NSString
            let largeWidth = text.size(withAttributes: [.font: NSFont.systemFont(ofSize: SharedTokens.fontCalloutSize * 1.5, weight: .medium)]).width
            print("Native title metrics: \(key), base width \(natural.width), 150 percent width \(largeWidth)")
            check(largeWidth >= natural.width * 1.4,
                  "150 percent native title retains its full text width: " + key)
            if key == "compat.row.campus" {
                check(largeWidth > 80,
                      "The campus title requires more than the former 80pt column at 150 percent")
            }
        }
        print("\(count) proxy assistant presentation assertions passed; detached native views only")
    }
}
