#if os(macOS)
import AppKit
import Combine
import SwiftUI
import UniformTypeIdentifiers
import Observation

enum PanelSection { case history, details }
enum AccountPurpose { case setup, login, correct }
enum PanelUtility: Hashable {
    case preferences, help, about

    var initialSize: CGSize {
        switch self {
        case .preferences: CGSize(width: 460, height: 416)
        case .help: CGSize(width: 400, height: 480)
        case .about: CGSize(width: 264, height: 290)
        }
    }
}

enum PanelFilter: String, CaseIterable {
    case incidents, samples, events
    var title: String {
        switch self {
        case .incidents: SharedCopy.t("workspace.panel.incidents")
        case .samples: SharedCopy.t("workspace.panel.checks")
        case .events: SharedCopy.t("workspace.panel.actions")
        }
    }
}
enum PreferencePane: String, CaseIterable {
    case account, probe, general
    var title: String {
        switch self {
        case .account: SharedCopy.t("workspace.panel.signIn")
        case .probe: SharedCopy.t("workspace.panel.check")
        case .general: SharedCopy.t("workspace.general")
        }
    }
    var symbol: PanelGlyph {
        switch self {
        case .account: .key
        case .probe: .wave
        case .general: .gear
        }
    }
}

@MainActor @Observable final class AccountDraft {
    var account = ""
    var password = "" {
        didSet { if password.isEmpty { hidePassword() } }
    }
    var area: CampusArea = .automatic
    private(set) var revealOwner: UUID?
    var revealed: Bool { revealOwner != nil }
    var failure: String?
    var complete: Bool { !account.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty && !password.isEmpty }

    // Editors share a draft, but only the editor that received the action may show it.
    func revealPassword(in owner: UUID) {
        guard !password.isEmpty else { return }
        revealOwner = owner
    }

    func hidePassword(in owner: UUID? = nil) {
        guard revealed, owner == nil || owner == revealOwner else { return }
        revealOwner = nil
    }

    func load(_ model: AppModel) {
        account = model.account
        password = model.password
        area = model.area
        hidePassword()
        failure = nil
    }
    func dirty(_ model: AppModel) -> Bool {
        account != model.account || password != model.password || area != model.area
    }
    func save(_ model: AppModel) -> Bool {
        guard model.permitsLocalUIChanges, complete, !model.busy else { return false }
        let user = account.trimmingCharacters(in: .whitespacesAndNewlines)
        guard user.utf8.count <= 256 && password.utf8.count <= 1024 else {
            failure = SharedCopy.t("account.invalid")
            return false
        }
        if user != model.account || password != model.password || !model.hasSavedCredentials {
            // Saving an account after deletion must not revive a hidden automatic mode.
            if !model.hasSavedCredentials && model.automaticLoginEnabled {
                model.setAutomaticLogin(false, keepChecking: true)
            }
            model.account = user
            model.password = password
            guard model.saveCredentials() else {
                model.revertCredentialDraft()
                failure = model.errorMessage ?? SharedCopy.t("account.saveFailed")
                model.errorMessage = nil
                hidePassword()
                return false
            }
        }
        model.area = area
        load(model)
        return true
    }
}

@MainActor @Observable final class HistorySelection {
    var filter: PanelFilter = .incidents
    var selected: UUID?
    var query = ""
    var searching = false
    var seekRevision = 0
    var focusRevision = 0
    let scroll = DashboardScrollPosition(followsEnd: true)

    var filterOptions: [PanelOption] {
        PanelOption.choices(PanelFilter.allCases, selected: filter, label: { $0.title }) { [weak self] choice in
            guard let self, filter != choice else { return }
            select(nil)
            filter = choice
        }
    }

    func search(_ enabled: Bool) {
        searching = enabled
        if enabled { focusRevision &+= 1 }
        else { query = "" }
    }
    func select(_ id: UUID?) {
        selected = id
        if id != nil { seekRevision &+= 1 }
    }
    func jump(to gap: UUID) {
        search(false)
        filter = .incidents
        select(gap)
    }
}

@MainActor @Observable final class PanelPreferences {
    @MainActor @Observable final class NetworkNameDraft {
        let id: String
        let original: String
        var name: String

        init(id: String, name: String) {
            self.id = id
            original = name
            self.name = name
        }
    }

    var tab: PreferencePane = .account
    var selectedNetwork: String?
    private(set) var networkNameDraft: NetworkNameDraft?
    var renaming: String? { networkNameDraft?.id }
    var hasNetworkNameChanges: Bool {
        guard let draft = networkNameDraft else { return false }
        return draft.name != draft.original
    }
    private let model: AppModel
    @ObservationIgnored private var networkChanges: AnyCancellable?

    init(_ model: AppModel) {
        self.model = model
        // A record can disappear while the settings window is closed.
        networkChanges = model.$rememberedNetworks.sink { [weak self] records in
            guard let self else { return }
            if let selectedNetwork, !records.contains(where: { $0.id == selectedNetwork }) { self.selectedNetwork = nil }
            if let renaming, !records.contains(where: { $0.id == renaming }) { networkNameDraft = nil }
        }
    }

    func beginRename(_ id: String) {
        guard model.permitsLocalUIChanges, !model.networkLabelsUnavailable,
              model.rememberedNetworks.contains(where: { $0.id == id }) else { return }
        if let renaming, renaming == id || hasNetworkNameChanges {
            selectedNetwork = renaming
            return
        }
        selectedNetwork = id
        networkNameDraft = NetworkNameDraft(id: id, name: model.networkLabels.entries[id]?.displayName ?? "")
    }

    func finishRename(_ draft: NetworkNameDraft, save: Bool) {
        guard networkNameDraft === draft else { return }
        if save {
            guard model.permitsLocalUIChanges, !model.networkLabelsUnavailable,
                  model.renameRememberedNetwork(id: draft.id, name: draft.name) else { return }
        }
        networkNameDraft = nil
    }

    var selectedWebsite: String?
    var websiteInput = ""
    var direct = false
    var focusAccount = 0
    var helpSearch = ""
    var expandedHelp = Set<String>()
    var licenseSelection: String?
    let bookmarks = PreferencePane.allCases.map { _ in DashboardScrollPosition() }
    var bookmark: DashboardScrollPosition { bookmarks[PreferencePane.allCases.firstIndex(of: tab) ?? 0] }
}

/// Owns only presentation state. In particular an incomplete draft cannot invalidate a probe.
@MainActor final class PanelSession: ObservableObject {
    let model: AppModel
    let draft = AccountDraft()
    let history = HistorySelection()
    lazy var walkthrough = PanelWalkthrough(self)
    let updates: ApplicationUpdates
    let preferences: PanelPreferences
    let report = DiagnosticReportExportCoordinator()
    let detailsScroll = DashboardScrollPosition()
    weak var owner: PanelController?
    @Published var lower: PanelSection?
    @Published var form: AccountPurpose?
    // Different networks can share a label. These dismissals never grant trust.
    @Published private var dismissedPrompts: [NetworkIdentity] = []
    // Expanding a section only changes its readers, never the status item or preferences.
    @Observable fileprivate final class DetailsSelection { var current: PanelStation? }
    private let detailsSelection = DetailsSelection()
    var station: PanelStation? {
        get { detailsSelection.current }
        set { detailsSelection.current = newValue }
    }
    @Published private(set) var receipt: PanelReceipt?
    private var recoveryWatch: AnyCancellable?
    private var receiptTimeout: Task<Void, Never>?
    private var recoveryOutcome: AnyCancellable?
    private var pathWatch: AnyCancellable?
    @Published var detached = false
    private var visibilityRevision: UInt64 = 0
    @Published var visible = false {
        didSet { if oldValue != visible { visibilityRevision &+= 1 } }
    }
    @Published var listHeight: CGFloat?
    @Published var displayHeight: CGFloat = 768
    @Published var appearance: AppearancePreference
    @Published private var keepCheckingWhenOff: Bool
    // While login is off, the checkbox reflects the running mode, not a future default.
    var backgroundChecks: Bool {
        enabled ? keepCheckingWhenOff : model.monitoringMode != .manual
    }
    var canEditWiFiPower: Bool {
        let wifi = model.wifiRecovery
        return model.permitsLocalUIChanges && (wifi.autoJoinEnabled || wifi.powerOnWhenDisconnected)
    }
    @Published var feedback: String?
    @Published var alertsEnabled: Bool
    @Published var bannerAccess: PanelNotifications.BannerAccess = .unknown
    @Published var testingNotification = false
    private var feedbackReset: Task<Void, Never>?
    private var savePanel: NSSavePanel?
    private var didOfferAccount: Bool
    private var lastCheck = -TimeInterval.infinity
    private var formRevision: UInt?
    private(set) var timeline = PanelTimeline()
    private var priorSamples: [ConnectionSample] = []
    private var timelineDay: Date?
    // At most three base lists and one search result. Only incidents use both sources.
    private var listSnapshot: (timeline: PanelTimeline, events: [ConnectionEvent], day: Date)?
    private var lists: [PanelFilter: HistoryCollection] = [:]
    private var searchResult: (filter: PanelFilter, word: String, rows: HistoryCollection)?

    func rows(for value: PanelTimeline) -> HistoryCollection {
        let now = model.presentationDate
        let events = model.events
        let filter = history.filter
        let word = history.query.trimmingCharacters(in: .whitespacesAndNewlines)
        let day = Calendar.current.startOfDay(for: now)
        if let snapshot = listSnapshot, snapshot.day == day {
            if snapshot.events != events { lists[.events] = nil; lists[.incidents] = nil }
            if snapshot.timeline != value { lists[.samples] = nil; lists[.incidents] = nil }
        } else {
            lists.removeAll(keepingCapacity: true)
        }
        listSnapshot = (value, events, day)
        if let result = searchResult, lists[result.filter] == nil { searchResult = nil }
        if let result = searchResult, result.filter == filter, result.word == word { return result.rows }
        let rows: HistoryCollection
        if let base = lists[filter] {
            rows = base
        } else {
            rows = HistoryCollection(timeline: value, events: events, now: now, filter: filter)
            lists[filter] = rows
        }
        guard !word.isEmpty else { return rows }
        let result = rows.matching(word)
        searchResult = (filter, word, result)
        return result
    }

    var reading: LinkPresentation {
        let dismissed = model.panelPromptIdentity.map(dismissedPrompts.contains) ?? false
        return .read(model, declined: dismissed ? model.networkEpochForPanel : nil)
    }
    func passing(over reading: LinkPresentation) -> String? {
        guard reading.position == .connected, reading.actions.isEmpty, !reading.isActive else { return nil }
        return feedback ?? (reading.question == nil && !reading.paused ? receipt?.text : nil)
    }
    var allowsNotifications: Bool { model.userInterfaceDefaults != nil }
    var enabled: Bool { model.hasSavedCredentials && model.automaticLoginEnabled }
    var mayEdit: Bool { model.permitsLocalUIChanges && !model.busy }
    var hasPendingEdits: Bool {
        draft.dirty(model) || !preferences.websiteInput.isEmpty || preferences.hasNetworkNameChanges
    }
    var readyToInstall: Bool {
        mayEdit && !model.networkDecisionPending && !model.systemPathIsChecking
            && !hasPendingEdits && !report.busy && !preferences.direct
    }
    var showsLoginArea: Bool {
        form != .setup || model.hasSavedCredentials || draft.area != .automatic || draft.area != model.area
    }

    init(_ model: AppModel) {
        self.model = model
        preferences = PanelPreferences(model)
        let defaults = model.userInterfaceDefaults
        updates = ApplicationUpdates(defaults: defaults, enabled: { [weak model] in
            guard let model else { return false }
            return !model.isPreview && model.permitsLocalUIChanges
        }, online: { [weak model] in
            guard let model else { return false }
            return model.isOnline || (model.systemPathAvailable && model.lastCheckedAt == nil)
        })
        appearance = AppearancePreference(rawValue: defaults?.string(forKey: "appearanceMode") ?? model.initialAppearance ?? "") ?? .system
        keepCheckingWhenOff = model.monitoringMode == .recover
            ? (defaults?.object(forKey: "checkWhenOff") as? Bool ?? true)
            : model.monitoringMode == .observe || (!model.legacyUserAtLaunch && model.monitoringMode == .manual)
        didOfferAccount = model.legacyUserAtLaunch || model.hasSavedCredentials || defaults?.bool(forKey: "offeredAccount") == true
        alertsEnabled = defaults?.bool(forKey: "actionNotifications") == true
        draft.load(model)
        watchRecovery()
    }
    func refreshedTimeline() -> PanelTimeline {
        let samples = model.health.samples
        let now = model.presentationDate
        let age = timelineDay.map { now.timeIntervalSince($0) } ?? .infinity
        if samples != priorSamples || age >= 60 || age < 0 {
            timeline = PanelTimeline(samples, now: now)
            priorSamples = samples
            timelineDay = now
        }
        return timeline
    }
    /// A receipt belongs to one background login and its own follow-up probes.
    private func watchRecovery() {
        pathWatch = model.$networkRevision.dropFirst().sink { [weak self] _ in
            self?.recoveryOutcome = nil
            self?.receipt = nil
        }
        recoveryWatch = model.$lastLoginObservation.dropFirst().sink { [weak self] value in
            guard let self else { return }
            self.recoveryOutcome = nil
            guard !self.visible, self.model.runningAutomaticOperation,
                  case .finished(let date, .success)? = value else { return }
            self.awaitRecoveryReceipt(at: date)
        }
    }

    private func awaitRecoveryReceipt(at date: Date) {
        // A partial verification can publish "online" before the remaining probes finish.
        // Stop listening as soon as ownership ends, even when no new status is published.
        let ended = model.objectWillChange.filter { [weak model] in model?.runningAutomaticOperation != true }
        recoveryOutcome = model.$engineStatus.dropFirst().prefix(untilOutputFrom: ended)
            .filter { [weak model] status in
                guard status == "online", let model, model.runningAutomaticOperation,
                      let check = model.lastInternetCheck, !check.wasCancelled else { return false }
                if check.base.mode == .complete { return check.completeBasePassed }
                return check.base.online && [check.base.appleResult, check.base.microsoftResult].allSatisfy {
                    $0.succeeded || $0.state == .notCompleted
                }
            }
            .first()
            .sink { [weak self] _ in
                guard let self, !self.visible else { return }
                self.receiptTimeout?.cancel()
                self.receipt = PanelReceipt(at: date, count: (self.receipt?.count ?? 0) + 1)
            }
    }
    func appear(refresh: Bool = true) {
        visible = true
        recoveryOutcome = nil
        receiptTimeout?.cancel()
        if let current = receipt {
            receiptTimeout = Task { @MainActor [weak self] in
                do { try await Task.sleep(for: .seconds(5.2)) } catch { return }
                if self?.receipt == current { self?.receipt = nil }
            }
        }
        maybeOfferAccount()
        if refresh && model.hasNetworkObservation && !model.isPreview { _ = model.refreshOnPanelOpen() }
    }
    func maybeOfferAccount() {
        guard visible, !walkthrough.active, !didOfferAccount, !model.hasSavedCredentials, !model.busy, model.permitsLocalUIChanges,
              model.displayedConnectivity?.online == true, reading.showsResult, form == nil else { return }
        showForm(.setup)
    }
    func dismiss() {
        visible = false
        draft.hidePassword()
        model.cancelPendingManualNetworkRead()
    }
    func switchSection(_ section: PanelSection?, toggle: Bool = true) {
        if form != nil { hideForm() }
        lower = toggle && lower == section ? nil : section
        if lower == .details { station = needsConnectionRetry ? .link : reading.suspect }
        if lower == nil { listHeight = nil }
    }
    func show(_ target: PanelStation) {
        if form != nil || lower != .details {
            switchSection(.details, toggle: false)
            station = target
        } else {
            station = station == target ? nil : target
        }
        if let station, let stop = WalkStop(rawValue: station.rawValue) { walkthrough.follow(stop) }
    }
    func showForm(_ purpose: AccountPurpose) {
        guard model.permitsLocalUIChanges else { return }
        draft.hidePassword()
        formRevision = model.networkRevision
        form = purpose
        if purpose != .setup { walkthrough.finish() }
        else { walkthrough.follow(.automatic) }
    }
    func hideForm(markOffered: Bool = true) {
        if markOffered && form == .setup {
            didOfferAccount = true
            model.userInterfaceDefaults?.set(true, forKey: "offeredAccount")
        }
        form = nil
        formRevision = nil
        draft.hidePassword()
    }
    func applyForm(login: Bool) {
        guard visible, form != nil, mayEdit else { return }
        let setup = form == .setup
        let sameConnection = formRevision == model.networkRevision
        guard sameConnection || !login && !setup else {
            formRevision = model.networkRevision
            draft.failure = SharedCopy.t("workspace.panel.changed")
            return
        }
        guard draft.save(model) else { return }
        hideForm()
        if setup {
            setAutomatic(true)
            if model.canVerifyAndRememberNetwork && model.shouldOfferRememberNetwork { model.verifyAndRememberCurrentNetwork() }
        } else if login {
            requestLogin()
        } else {
            say(SharedCopy.t("workspace.panel.saved"))
        }
    }
    func setAutomatic(_ enabled: Bool, fromPreferences: Bool = false) {
        guard model.permitsLocalUIChanges else { return }
        if enabled && (!model.hasSavedCredentials || draft.dirty(model)) {
            if fromPreferences {
                if !draft.complete { preferences.focusAccount &+= 1 }
                draft.failure = SharedCopy.t("workspace.panel.needCredentials")
            } else { showForm(.setup) }
            return
        }
        model.setAutomaticLogin(enabled, keepChecking: backgroundChecks)
        if enabled {
            dismissedPrompts.removeAll { $0 == model.panelPromptIdentity }
        }
    }
    func setBackground(_ value: Bool) {
        guard model.permitsLocalUIChanges else { return }
        keepCheckingWhenOff = value
        model.userInterfaceDefaults?.set(value, forKey: "checkWhenOff")
        if !enabled { model.setAutomaticLogin(false, keepChecking: value) }
    }
    func changeAppearance(_ value: AppearancePreference) {
        guard model.permitsLocalUIChanges else { return }
        appearance = value
        model.userInterfaceDefaults?.set(value.rawValue, forKey: "appearanceMode")
    }
    // The same local observation updates both the live route and diagnostic evidence.
    // Never present a second, diagnostics-only read as a way to recover the connection.
    var needsConnectionRetry: Bool { model.hasNetworkObservation && model.systemPathAvailable && model.physicalIdentificationNeeded }
    func canRetryConnection(split: Bool) -> Bool {
        visible && form == nil && (lower == .details || split && lower == .history) && needsConnectionRetry && !model.busy && !model.isMaintaining
            && !model.networkDecisionPending && !model.networkInformationRefreshing
    }
    var connectionIssue: String {
        if model.connectionReadFailed { return SharedCopy.t("env.identification.readFailed") }
        return model.physicalDiagnostics == nil ? SharedCopy.t("env.identification.unavailable") : model.physicalIdentificationDetail
    }
    func retryConnection(revision: UInt, split: Bool = false) {
        guard canRetryConnection(split: split), revision == model.networkRevision else { return }
        model.refreshDisplayedNetwork()
    }
    var canCheck: Bool {
        !model.busy && !model.systemPathIsChecking && model.canStartManualCheck && model.systemPathAvailable
    }
    // Menu items can outlive the state in which they were created. A check
    // request must never turn into cancellation of a newer automatic round.
    func check(full: Bool = false) {
        let now = ProcessInfo.processInfo.systemUptime
        guard canCheck, now - lastCheck >= 0.4 else { return }
        lastCheck = now
        if !model.networkAvailable {
            if full { model.refreshSystemCompletelyOnce() } else { model.refreshSystemConnectivity() }
        }
        else if full { model.checkCompletelyOnce() }
        else { model.checkConnection() }
    }
    func stopDisplayedCheck(revision: UInt) {
        guard visible, revision == model.networkRevision, !model.isMaintaining,
              ProcessInfo.processInfo.systemUptime - lastCheck >= 0.4 else { return }
        let current = reading
        guard current.isActive, current.actions.isEmpty else { return }
        model.stopPanelCheck()
    }
    func stop() {
        if model.wifiRecovery.status == .searching { model.wifiRecovery.cancelCurrentSearch() }
        else { model.stopPanelCheck() }
    }
    /// The sheet is asynchronous. Its consent belongs to one visible panel and one suspension.
    func resumeApproval(_ action: LinkAction = .resume) -> (() -> Void)? {
        guard action == .resume || action == .repairJournal,
              visible, mayEdit, reading.actions.contains(action) else { return nil }
        guard !draft.dirty(model) else {
            showForm(.correct)
            draft.failure = SharedCopy.t("workspace.panel.needCredentials")
            return nil
        }
        guard let confirmation = model.recoveryConfirmation,
              confirmation.repairsJournal == (action == .repairJournal) else { return nil }
        let presentation = visibilityRevision
        return { [weak self] in
            guard let self, self.visible, self.visibilityRevision == presentation, self.mayEdit,
                  !self.draft.dirty(self.model), self.reading.actions.contains(action) else { return }
            self.model.resumeAutomaticRecovery(confirmation: confirmation)
        }
    }

    func perform(_ action: LinkAction, from snapshot: LinkPresentation, revision: UInt) {
        guard visible, !model.isMaintaining, revision == model.networkRevision,
              snapshot.attachment == model.networkEpochForPanel,
              snapshot.offers(action), reading.offers(action) else { return }
        switch action {
        case .check, .testAgain: check()
        case .full: check(full: true)
        case .cancel: stop()
        case .login, .retryLogin: requestLogin()
        case .loginForm: showForm(.login)
        case .update: showForm(.correct)
        case .account: owner?.openPreferences(.account)
        case .deny:
            guard let id = model.panelPromptIdentity, !dismissedPrompts.contains(id) else { return }
            dismissedPrompts = Array(dismissedPrompts.suffix(63)) + [id]
        case .allow: addNetwork(.allow, revision: revision)
        case .once:
            model.authorizeCurrentNetwork()
            if model.currentNetworkAuthorized { say(SharedCopy.t("workspace.panel.onceNow")) }
        case .teaching, .dormitory:
            guard mayEdit, model.canAuthenticate else { return }
            let selected: CampusArea = action == .teaching ? .teaching : .dormitory
            if draft.dirty(model) {
                draft.area = selected
                showForm(.login)
                return
            }
            model.area = selected
            draft.area = selected
            requestLogin()
        case .force:
            if let login = PanelLoginOffer(model), login.force && !login.inMenu { confirmLogin(login) }
        case .resume, .repairJournal:
            guard let approve = resumeApproval(action) else { return }
            let repair = action == .repairJournal
            let reason = model.pausedForAutomatic ? model.strongestHoldMessage : reading.subtitle
            owner?.confirm(title: SharedCopy.t(repair ? "workspace.panel.journalTitle" : "workspace.panel.resumeTitle"),
                detail: repair ? SharedCopy.t("workspace.panel.journalDetail") : reason,
                action: repair ? action.label : SharedCopy.t("workspace.routeResume"), completion: approve)
        case .wireless: openSystemSettings("com.apple.wifi-settings-extension")
        case .location: requestPermission()
        case .find, .retryFind: findWiFi()
        case .direct: owner?.openPreferences(.probe, direct: true)
        }
    }
    func requestLogin() {
        guard mayEdit, model.networkAvailable else { return }
        if let approve = manualLoginApproval() {
            owner?.confirm(title: SharedCopy.t("workspace.panel.manualConsent"), detail: SharedCopy.t("workspace.panel.manualExplanation"),
                           action: SharedCopy.t("workspace.panel.allow"), completion: approve)
            return
        }
        guard model.canAuthenticate else { return }
        if !model.hasSavedCredentials || draft.dirty(model) {
            showForm(.login)
        } else {
            model.connect()
        }
    }
    /// Preferences can change while the other window owns the consent sheet.
    /// Bind the approval to its original action without retaining any credentials.
    func manualLoginApproval() -> (() -> Void)? {
        guard model.monitoringMode == .observe, mayEdit, model.networkAvailable else { return nil }
        let network = model.networkRevision, action = model.manualActionRevision
        let needsForm = !model.hasSavedCredentials || draft.dirty(model)
        return { [weak self] in
            guard let self, self.mayEdit, self.model.networkAvailable, self.model.monitoringMode == .observe,
                  self.model.networkRevision == network, self.model.manualActionRevision == action else { return }
            self.model.enableManualLoginWhileObserving()
            // Reverting an edit must not turn an invitation to review into a submission.
            if needsForm { self.showForm(.login) }
            else { self.requestLogin() }
        }
    }
    func confirmLogin(_ login: PanelLoginOffer) {
        guard visible, mayEdit, !draft.dirty(model), login == PanelLoginOffer(model),
              let confirmation = login.force ? model.forcedLoginConfirmation() : model.partialLoginConfirmation() else { return }
        owner?.confirm(title: SharedCopy.t(login.force ? "workspace.panel.forceTitle" : "internet.partial.loginWarning.title"),
                       detail: SharedCopy.t(login.force ? "workspace.panel.forceExplanation" : "workspace.panel.partialLoginExplanation"),
                       action: SharedCopy.t(login.force ? "workspace.panel.forceConfirm" : "internet.partial.loginWarning.continue")) { [weak self] in
            guard let self, self.visible, self.mayEdit, !self.draft.dirty(self.model), login == PanelLoginOffer(self.model) else { return }
            if login.force { self.model.connectEvenIfOnline(confirmation: confirmation) }
            else { self.model.connectAfterPartialCheck(confirmation) }
        }
    }
    /// The + button must never save all attached networks, nor silently change
    /// from remembering one network to granting temporary permission.
    var addNetworkAction: LinkAction? {
        if model.sessionOnlyTrust {
            guard !model.currentNetworkAuthorized, model.canTrustCurrentNetwork,
                  !model.networkRemembered || model.needsNetworkMemoryUpdate else { return nil }
            return .once
        }
        return model.shouldOfferRememberNetwork && model.networkAvailable ? .allow : nil
    }

    func canRevoke(_ trust: AppModel.SessionTrust) -> Bool {
        visible && mayEdit && !model.networkInformationRefreshing && !model.networkDecisionPending
            && model.sessionTrust == trust
    }

    func revokeApproval(_ trust: AppModel.SessionTrust) -> (() -> Void)? {
        guard canRevoke(trust) else { return nil }
        let presentation = visibilityRevision
        return { [weak self] in
            guard let self, self.visibilityRevision == presentation, self.canRevoke(trust) else { return }
            self.model.revokeCurrentNetworkAuthorization()
        }
    }

    func addNetwork(_ action: LinkAction, revision: UInt) {
        guard mayEdit, revision == model.networkRevision, action == addNetworkAction else { return }
        if action == .allow, model.canVerifyAndRememberNetwork { model.verifyAndRememberCurrentNetwork() }
        if action == .once, model.canTrustCurrentNetwork { model.authorizeCurrentNetwork() }
    }

    func findWiFi() {
        let wifi = model.wifiRecovery
        guard model.permitsLocalUIChanges, !model.systemPathAvailable else { return }
        guard wifi.canOfferSearch, !wifi.allowedNetworks.isEmpty, !wifi.selectedNetworkIDs.isEmpty else {
            owner?.openPreferences(.account)
            return
        }
        if wifi.permissionStatus != .authorized { requestPermission(); return }
        if wifi.autoJoinEnabled {
            guard wifi.canRetrySelectedNetworks else { return }
            wifi.retrySelectedNetworks()
        } else {
            wifi.searchOnce()
        }
    }
    func requestPermission() {
        guard model.permitsLocalUIChanges else { return }
        if model.wifiRecovery.permissionStatus == .denied { openSystemSettings("com.apple.preference.security?Privacy_LocationServices") }
        else { model.wifiRecovery.requestWiFiNamePermission() }
    }
    private func openSystemSettings(_ pane: String) {
        guard !model.isPreview, let url = URL(string: "x-apple.systempreferences:" + pane) else { return }
        NSWorkspace.shared.open(url)
    }

    func showsHistory(width: CGFloat) -> Bool {
        form == nil && (lower == .history || (lower != nil && detached && width >= DashboardLayout.splitWidth))
    }

    @discardableResult func escape(width: CGFloat = 0) -> Bool {
        if form != nil { hideForm() }
        else if showsHistory(width: width) && history.searching { history.search(false) }
        else if showsHistory(width: width) && history.selected != nil { history.select(nil) }
        else if lower != nil { switchSection(nil) }
        else if model.busy || model.systemPathIsChecking || model.wifiRecovery.status == .searching { stop() }
        else { return false }
        return true
    }

    func say(_ text: String) {
        feedbackReset?.cancel()
        feedback = text
        feedbackReset = Task { [weak self] in
            do { try await Task.sleep(for: .seconds(3)) } catch { return }
            self?.feedback = nil
        }
    }

    func copySummary() {
        let content = model.diagnosticSummary
        NSPasteboard.general.clearContents()
        say(SharedCopy.t(NSPasteboard.general.setString(content, forType: .string) ? "records.copyDone" : "records.copyFailed"))
    }
    func chooseExport() {
        guard !model.isMaintaining, report.beginChoosing() else { return }
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.json]
        panel.nameFieldStringValue = "SZUConnect-diagnostics.json"
        panel.canCreateDirectories = true
        savePanel = panel
        let completion: (NSApplication.ModalResponse) -> Void = { [weak self] response in
            guard let self else { return }
            self.savePanel = nil
            guard response == .OK, let destination = panel.url, self.report.state == .choosing, !self.model.isMaintaining else {
                self.report.selectionCancelled(); return
            }
            let identity = DiagnosticCrashIdentity(bundleIdentifier: Bundle.main.bundleIdentifier ?? "",
                version: AppBuildInfo.version, build: AppBuildInfo.build,
                executablePath: Bundle.main.executableURL?.standardizedFileURL.path ?? "")
            self.report.start(snapshot: self.model.diagnosticExportData, destination: destination, identity: identity,
                              allowCrashCollection: self.model.canCollectCrashMetadata)
        }
        if let window = NSApp.keyWindow { panel.beginSheetModal(for: window, completionHandler: completion) }
        else { panel.begin(completionHandler: completion) }
    }
    func cancelExport() { savePanel?.cancel(nil); savePanel = nil; report.cancel() }
}
#endif
