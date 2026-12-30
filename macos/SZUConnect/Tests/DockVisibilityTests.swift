import AppKit

@main
struct DockVisibilityTests {
    static func main() {
        var count = 0
        func expect(_ value: NSApplication.ActivationPolicy, _ wanted: NSApplication.ActivationPolicy, _ message: String) {
            precondition(value == wanted, message)
            count += 1
            print("PASS: " + message)
        }
        func policy(_ windows: [DockWindowState] = [], always: Bool = false, interaction: Bool = false) -> NSApplication.ActivationPolicy {
            DockVisibilityDecision.policy(alwaysShow: always, windows: windows, interacting: interaction)
        }
        let open = DockWindowState(isOpen: true, isVisible: true, isMiniaturized: false, appIsHidden: false)
        let minimized = DockWindowState(isOpen: true, isVisible: false, isMiniaturized: true, appIsHidden: false)
        let hidden = DockWindowState(isOpen: true, isVisible: false, isMiniaturized: false, appIsHidden: true)
        let closed = DockWindowState(isOpen: false, isVisible: true, isMiniaturized: false, appIsHidden: true)
        expect(policy(), .accessory, "Default background launch needs no Dock tile")
        expect(policy([open]), .regular, "A user window retains its Dock tile")
        expect(policy([minimized]), .regular, "Minimizing is not closing")
        expect(policy([hidden]), .regular, "Hiding is not closing")
        expect(policy([closed]), .accessory, "A closing window cannot be revived by a stale visible or hidden flag")
        expect(policy([closed, open]), .regular, "Closing the dashboard preserves a separate user dialog")
        expect(policy([closed], interaction: true), .regular, "An active system interaction defers switching to background")
        expect(policy([closed]), .accessory, "Finishing the interaction returns to the actual window state")
        expect(policy(always: true), .regular, "Always-show applies without an open window")
        expect(policy([closed], always: true), .regular, "Always-show survives the final window closing")
        expect(policy([open], always: false), .regular, "Disabling always-show retains an open window")
        expect(policy([closed], always: false), .accessory, "Disabling always-show with no window restores background mode")
        var sheet = DockWindowState(isOpen: true, isVisible: false, isMiniaturized: false, appIsHidden: false)
        expect(policy([sheet]), .accessory, "A window ordered out is not visible")
        sheet.hasSheet = true
        expect(policy([sheet]), .regular, "An attached sheet retains the Dock while its parent is transitioning")
        sheet.isOpen = false
        expect(policy([sheet]), .accessory, "A stale sheet never revives a closed window")
        // All fields that affect visibility must invalidate the update comparison.
        for bits in 0..<32 {
            let state = DockWindowState(isOpen: bits & 1 != 0, isVisible: bits & 2 != 0,
                isMiniaturized: bits & 4 != 0, appIsHidden: bits & 8 != 0, hasSheet: bits & 16 != 0)
            for other in 0..<32 {
                let next = DockWindowState(isOpen: other & 1 != 0, isVisible: other & 2 != 0,
                    isMiniaturized: other & 4 != 0, appIsHidden: other & 8 != 0, hasSheet: other & 16 != 0)
                precondition((state == next) == (bits == other))
            }
        }
        print("All 1,024 Dock window state pairs compared")
        print("Dock visibility contracts: \(count) passed")
    }
}
