import Foundation
import Observation

@Observable final class ConnectionPageState {
    var routeStop: Int?
    var newWebsite = ""
    var setupExpanded = true
    var environmentExpanded = false
    var passwordFocused = false
}

/// Individual license choices survive a temporary group collapse, within this About presentation only.
struct LicenseDisclosureState {
    var groupExpanded = false
    private(set) var expandedIDs: Set<String> = []
    func isExpanded(_ id: String) -> Bool { expandedIDs.contains(id) }
    mutating func setExpanded(_ id: String, _ expanded: Bool) {
        if expanded { expandedIDs.insert(id) } else { expandedIDs.remove(id) }
    }
}
