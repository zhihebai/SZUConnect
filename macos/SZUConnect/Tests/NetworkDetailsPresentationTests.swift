import Foundation

@main
struct NetworkDetailsPresentationTests {
    @MainActor static func main() {
        var passed = 0
        func check(_ condition: Bool, _ name: String) {
            precondition(condition, name)
            passed += 1
            print("PASS: \(name)")
        }

        var nav = DashboardNavigation()
        check(nav.page == .connection && nav.previous == nil, "Start on connection")
        nav.back()
        check(nav.previous == nil, "Back at the root has no effect")
        for origin in AppPage.allCases where origin != .network {
            nav = DashboardNavigation()
            nav.visit(origin)
            let start = nav
            nav.visit(.network)
            check(nav.page == .network && nav.previous == origin, "Network details open from the requested page")
            let opened = nav
            nav.visit(.network)
            check(opened == nav, "Repeat request never closes details")
            nav.visit(.websites)
            nav.visit(.network)
            check(nav == opened, "Return removes descendants and preserves the original caller")
            nav.back()
            check(nav == start, "Back restores the parent")
        }
        nav.showStep("network")
        check(nav.page == .network && nav.previous == .connection, "Tutorial enters network details")
        nav.showStep("wifiRecovery")
        check(nav.page == .wifiRecovery && nav.previous == .settings, "Wi-Fi step has a settings parent")
        nav.showStep("status")
        check(nav == DashboardNavigation(), "Status resets the tutorial trail")
        for a in AppPage.allCases {
            for b in AppPage.allCases {
                nav.visit(a)
                nav.visit(b)
                let full = nav.trail + [nav.page]
                check(full.first == .connection && Set(full).count == full.count, "No cycles on cross navigation")
            }
        }
        print("\(passed) network details presentation assertions passed")
    }
}
