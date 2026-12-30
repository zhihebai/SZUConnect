import AppKit
import SwiftUI

@main
struct HelpPresentationTests {
    @MainActor static func main() throws {
        var passed = 0
        func check(_ condition: Bool, _ name: String) {
            guard condition else { fatalError("FAIL: \(name)") }
            passed += 1
            print("PASS: \(name)")
        }
        let state = HelpDisclosureState()
        check(!state.firstUseExpanded && state.expandedFAQs.isEmpty, "new help session starts collapsed")
        state.faq("wifi").wrappedValue = true
        check(!state.firstUseExpanded && state.faq("wifi").wrappedValue, "FAQ expansion leaves first use collapsed")
        state.firstUseExpanded = true
        state.faq("cleanup").wrappedValue = true
        state.faq("wifi").wrappedValue = false
        check(state.firstUseExpanded && state.faq("cleanup").wrappedValue && !state.faq("wifi").wrappedValue,
              "first use and individual FAQ choices remain independent")
        let reopenedSession = state
        check(reopenedSession.firstUseExpanded && reopenedSession.faq("cleanup").wrappedValue,
              "dashboard-owned session keeps choices when help is reopened")
        let otherSession = HelpDisclosureState()
        check(!otherSession.firstUseExpanded && otherSession.expandedFAQs.isEmpty,
              "another session does not inherit previous choices or write preferences")

        let source = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[1]))
        let copy = try JSONSerialization.jsonObject(with: source) as! [String: Any]
        func text(_ path: String) -> String {
            var value: Any = copy
            for key in path.split(separator: ".") { value = (value as! [String: Any])[String(key)]! }
            return (value as? String) ?? (value as! [String: String])["mac"]!
        }
        func lineCount(_ text: String, width: CGFloat, size: CGFloat) -> Int {
            let storage = NSTextStorage(string: text, attributes: [.font: NSFont.systemFont(ofSize: size)])
            let layout = NSLayoutManager()
            let container = NSTextContainer(size: NSSize(width: width, height: .greatestFiniteMagnitude))
            container.lineFragmentPadding = 0
            storage.addLayoutManager(layout); layout.addTextContainer(container)
            layout.ensureLayout(for: container)
            var count = 0
            layout.enumerateLineFragments(forGlyphRange: NSRange(location: 0, length: layout.numberOfGlyphs)) { _, _, _, _, _ in count += 1 }
            return count
        }
        let compactKeys = ["internet.targets.detail", "internet.strategyScope", "website.strategy.system.detail",
            "website.strategy.direct.detail", "setup.helpAccount", "setup.helpCheck", "setup.helpMemory",
            "setup.helpRecovery", "setup.wifi.body", "guide.wifi.body", "workspace.panel.offlineDetail", "help.faq.wifi.a", "help.faq.cleanup.a", "help.faq.vpn.a"]
        for key in compactKeys {
            for (index, paragraph) in text(key).components(separatedBy: "\n\n").enumerated() {
                for size: CGFloat in [14, 20] {
                    check(lineCount(paragraph, width: 404, size: size) <= 2,
                          "compact text fits two lines at \(size)pt: \(key) paragraph \(index)")
                }
            }
        }
        check(text("info.proxyModes.body").contains("macOS") && !text("info.proxyModes.body").contains("Windows"),
              "Mac proxy explanation describes its own system")
        let simultaneousProxyNote = "同时使用系统代理和 TUN 时，请检查 TUN 的直连规则。"
        check(text("info.proxyModes.body").components(separatedBy: "\n\n").contains(simultaneousProxyNote),
              "Proxy and TUN overlap is explained in its own short paragraph")
        for size: CGFloat in [14, 20] {
            check(lineCount(simultaneousProxyNote, width: 404, size: size) <= 2,
                  "Proxy and TUN overlap remains readable in compact large-type layout at \(size)pt")
        }
        check(text("help.faq.wifi.a").contains("仅支持无需无线密码"), "Mac help retains encrypted Wi-Fi platform limit")
        let cleanup = text("help.faq.cleanup.a")
        check(cleanup.contains("只清除钥匙串中的校园凭据") && cleanup.contains("保留当前连接"),
              "account deletion is distinct from network logout")
        check(cleanup.contains("设置 → 通用") && !cleanup.contains("设置 → 关于"), "cleanup opens from General")
        for key in ["workspace.panel.offlineDetail", "setup.wifi.body", "guide.wifi.body", "help.faq.wifi.a"] {
            let copy = text(key)
            check(copy.contains(text("workspace.panel.autoJoin")) && copy.contains(text("workspace.panel.include")),
                  "Wi-Fi instructions match both switches on the Login pane: \(key)")
            check(SharedCopy.t(key) == copy, "Generated Wi-Fi steps match the source: \(key)")
        }
        // Exercise generated platform text too. A branch like uninstall.mac contains
        // subkeys, whereas a leaf like permissionDetail contains per-platform strings.
        let hints = SharedCopy.table.filter { key, _ in
            ["workspace.panel.", "wifiRecovery.status.", "uninstall.mac.", "hold."].contains { key.hasPrefix($0) }
        }
        for key in ["uninstall.mac.location", "wifiRecovery.permissionDetail", "wifiRecovery.status.paused"] {
            check(!SharedCopy.t(key).isEmpty && SharedCopy.t(key) == text(key),
                  "Generated instructions match their source: \(key)")
        }
        check(hints.values.allSatisfy { !$0.contains("连接页") && !$0.contains("“继续自动重连”") },
              "Recovery instructions refer to available panel actions")
        let include = text("workspace.panel.include")
        check(text("workspace.panel.offlineDetail").contains(include) && text("wifiRecovery.status.noSelection").contains(include),
              "Wi-Fi help and the missing-selection hint name the same per-network checkbox")
        check(text("wifiRecovery.status.wifiOff").contains(text("workspace.panel.powerOn")),
              "Radio-off guidance uses the actual permission label")
        let secured = text("wifiRecovery.status.systemConnectionRequired")
        check(secured.contains("密码") && secured.contains("系统设置"), "Secured networks direct the user to system settings")
        let info = try Data(contentsOf: URL(fileURLWithPath: CommandLine.arguments[2]))
        let plist = try PropertyListSerialization.propertyList(from: info, format: nil) as! [String: Any]
        for key in ["NSLocationUsageDescription", "NSLocationWhenInUseUsageDescription"] {
            let message = plist[key] as? String ?? ""
            check(message.contains("Wi-Fi 名称") && message.contains("找回") &&
                  lineCount(message, width: 248, size: 13) <= 2, "Location prompt explains Wi-Fi recovery: \(key)")
        }
        for (key, value) in hints where key.hasPrefix("wifiRecovery.status.") {
            check(lineCount(value, width: 208, size: 11) <= 2, "Brief Wi-Fi status: \(key)")
        }
        for key in ["workspace.panel.comparisonInfo", "workspace.panel.comparisonDirect",
                    "proxyAssistant.verge.tunDetail", "workspace.panel.offlineDetail",
                    "workspace.panel.proxyDetail"] {
            for paragraph in text(key).components(separatedBy: "\n\n") {
                check(lineCount(paragraph, width: 248, size: 12) <= 3, "Short panel explanation at standard size: \(key)")
                check(lineCount(paragraph, width: 248, size: 20) <= 5, "Short panel explanation at large size: \(key)")
            }
        }
        print("\(passed) help presentation assertions passed")
    }
}
