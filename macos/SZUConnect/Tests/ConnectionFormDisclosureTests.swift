import Foundation

@main
struct ConnectionFormDisclosureTests {
    static func main() {
        var passed = 0
        func check(_ condition: Bool, _ name: String) {
            guard condition else { fatalError("FAIL: \(name)") }
            passed += 1
            print("PASS: \(name)")
        }
        let dashboard = ConnectionPageState()
        var nav = DashboardNavigation()
        check(dashboard.newWebsite.isEmpty && dashboard.setupExpanded, "A new dashboard can start setup")
        check(!dashboard.environmentExpanded && !dashboard.passwordFocused, "Advanced settings and password focus start inactive")
        nav.visit(.account)
        check(nav.page == .account && nav.previous == .connection, "Account has its own editor")
        nav.visit(.websites)
        dashboard.newWebsite = "https://draft.example.test"
        dashboard.setupExpanded = false
        nav.visit(.network)
        dashboard.environmentExpanded = true
        nav.back()
        check(nav.page == .websites && nav.previous == .account, "Return to the original editor")
        let returned = dashboard
        check(returned.environmentExpanded && !returned.setupExpanded, "Disclosure choices survive navigation")
        nav.back()
        check(nav.page == .account, "The account editor is reachable on return")
        for page in AppPage.allCases {
            nav.visit(page)
            check(dashboard.newWebsite == "https://draft.example.test", "Navigation keeps unsubmitted text")
        }
        check(returned.newWebsite == "https://draft.example.test", "A draft survives a page change without being saved")
        check(ConnectionPageState().newWebsite.isEmpty, "A fresh dashboard does not inherit a website draft")
        var licenses = LicenseDisclosureState()
        check(!licenses.groupExpanded && licenses.expandedIDs.isEmpty, "new About license group starts collapsed")
        licenses.groupExpanded = true
        licenses.setExpanded("project", true)
        licenses.setExpanded("curl", true)
        licenses.groupExpanded = false
        check(licenses.isExpanded("project") && licenses.isExpanded("curl"), "group collapse preserves individual license choices")
        licenses.groupExpanded = true
        licenses.setExpanded("project", false)
        check(!licenses.isExpanded("project") && licenses.isExpanded("curl"), "each license remains independently collapsible")
        let reopenedAbout = LicenseDisclosureState()
        check(!reopenedAbout.groupExpanded && reopenedAbout.expandedIDs.isEmpty, "reopened About starts with fresh disclosure state")
        print("\(passed) form and license disclosure assertions passed")
    }
}
