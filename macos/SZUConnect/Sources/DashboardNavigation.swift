import Foundation

enum AppPage: String, CaseIterable {
    case connection, records, settings, recovery, account, websites, network, memories, wifiRecovery

    var titleKey: String {
        switch self {
        case .connection: "app.name"
        case .settings, .records: "nav." + rawValue
        case .recovery: "dashboard.guard"
        case .account: "account.title"
        case .websites: "internet.targets.title"
        case .network: "dashboard.network"
        case .memories: "memory.title"
        case .wifiRecovery: "wifiRecovery.title"
        }
    }

    var isPreference: Bool { self == .settings || self == .wifiRecovery || self == .memories }
}

/// Revisiting an ancestor truncates the back stack.
struct DashboardNavigation: Equatable {
    private(set) var page: AppPage = .connection
    private(set) var trail = [AppPage]()
    var previous: AppPage? { trail.last }

    mutating func visit(_ target: AppPage) {
        guard target != page else { return }
        if let i = trail.firstIndex(of: target) {
            trail.removeSubrange(i...)
        } else {
            trail.append(page)
        }
        page = target
    }

    mutating func back() {
        if let previous = trail.popLast() { page = previous }
    }

    mutating func showStep(_ section: String) {
        self = DashboardNavigation()
        switch section {
        case "guard": visit(.recovery)
        case "startup": visit(.settings)
        case "wifiRecovery": visit(.settings); visit(.wifiRecovery)
        default: visit(AppPage(rawValue: section) ?? .connection)
        }
    }
}
