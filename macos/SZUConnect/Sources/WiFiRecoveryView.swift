#if os(macOS)
extension WiFiRecoveryController {
    var displayStatus: String {
        switch status {
        case .disabled: return SharedCopy.t("wifiRecovery.status.disabled")
        case .paused: return SharedCopy.t("wifiRecovery.status.paused")
        case .connected: return SharedCopy.t("wifiRecovery.status.connected")
        case .noKnownNetworks: return SharedCopy.t("wifiRecovery.status.noKnownNetworks")
        case .noSelection: return SharedCopy.t("wifiRecovery.status.noSelection")
        case .searching: return SharedCopy.t("wifiRecovery.status.searching")
        case .waiting: return searchCancelled ? SharedCopy.t("workspace.panel.searchCancelled")
            : SharedCopy.t("wifiRecovery.status.waiting")
        case .wifiOff: return SharedCopy.t("wifiRecovery.status.wifiOff")
        case .poweredOn: return SharedCopy.t("wifiRecovery.status.poweredOn")
        case .joined: return SharedCopy.t("wifiRecovery.status.joined")
        case .systemConnectionRequired: return SharedCopy.t("wifiRecovery.status.systemConnectionRequired")
        case .permissionRequired: return SharedCopy.t("wifiRecovery.status.permissionRequired")
        case .unavailable: return SharedCopy.t("wifiRecovery.status.unavailable")
        case .connectionUnclear: return SharedCopy.t("wifiRecovery.status.connectionUnclear")
        case .failed: return SharedCopy.t("wifiRecovery.status.failed")
        }
    }
}
#endif
