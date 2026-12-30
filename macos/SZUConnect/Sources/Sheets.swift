#if os(iOS)
import SwiftUI

struct NetworkDetailsView: View {
    @EnvironmentObject private var model: AppModel
    @Binding var environmentExpanded: Bool

    var body: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
            connectivityComparison
            Divider()
            HStack(spacing: SharedTokens.spaceXs) {
                DisclosureHeader(isExpanded: $environmentExpanded) {
                    Text(SharedCopy.t("env.connectionAndProxy"))
                        .font(AppFont.callout.weight(.semibold)).accessibilityAddTraits(.isHeader)
                }
                .accessibilityIdentifier("network.environment.disclosure")
                InfoButton(topic: "proxyModes")
                Button {
                    model.refreshDisplayedNetwork()
                } label: {
                    HStack(spacing: SharedTokens.spaceXs) {
                        if model.networkInformationRefreshing { ProgressView().controlSize(.small) }
                        else { AppIcon(name: "refresh", size: 14) }
                        Text(SharedCopy.t("env.refresh"))
                    }
                    .frame(minHeight: 24)
                }
                .buttonStyle(.bordered)
                .disabled(model.busy || model.networkInformationRefreshing)
                .help(SharedCopy.t("env.identification.localOnly"))
                .accessibilityIdentifier("network.refresh")
            }
            if environmentExpanded { environmentTable }
            if let feedback = model.networkInformationFeedback {
                Text(feedback).font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                    .accessibilityIdentifier("network.refresh.feedback")
            }
        }
        .font(AppFont.callout)
    }

    private var environmentTable: some View {
        Grid(alignment: .leading, horizontalSpacing: SharedTokens.spaceL, verticalSpacing: SharedTokens.spaceS) {
            summaryRow("env.layer.access", value: model.connectionKindTitle, id: "access")
            summaryRow("env.layer.proxy", value: SharedCopy.t("env.proxy." + model.systemProxyKey), id: "proxy")
            summaryRow("env.layer.tunnel", value: SharedCopy.t("env.tunnel." + (model.tunnelActive ? "detected" : "notDetected")), id: "tunnel")
            Divider().gridCellUnsizedAxes(.horizontal)
            summaryRow("env.connectionDetails.interfaces", value: NetworkNaming.display(model.interfaceSummary), id: "interfaces")
            if let target = model.authenticationTargetName {
                summaryRow("env.connectionDetails.authenticationTarget", value: target, id: "authenticationTarget")
            }
            if let primary = model.systemPhysicalLabel {
                summaryRow("env.connectionDetails.systemPrimary", value: primary, id: "systemPrimary")
            }
            summaryRow("env.connectionDetails.campusService", value: SharedCopy.t("env.connectionDetails." + model.campusVerificationDisplayState),
                id: "campusService", highlighted: model.campusVerificationDisplayState == "confirmed")
        }
        .padding(.horizontal, SharedTokens.spaceS)
    }

    private func summaryRow(_ key: String, value: String, id: String, highlighted: Bool = false) -> some View {
        GridRow(alignment: .top) {
            Text(SharedCopy.t(key)).foregroundStyle(Color.token("textSecondary"))
            Text(value).frame(maxWidth: .infinity, alignment: .leading)
                .foregroundStyle(highlighted ? Color.tone("success") : Color.token("textPrimary"))
                .fixedSize(horizontal: false, vertical: true)
                .accessibilityIdentifier("network.environment." + id)
        }
    }

    private var comparisonAction: some View {
        let checking = !model.networkDecisionPending && (model.showsConnectivityProgress || model.physicalConnectivityChecking || model.systemConnectivityChecking)
        return ActionButton(title: SharedCopy.t(checking ? "action.cancel" : "action.check"), icon: checking ? "x" : "refresh") {
            if checking { model.cancelCurrentOperation() } else { model.checkConnection() }
        }
        .disabled(!checking && !model.canStartManualCheck)
        .accessibilityIdentifier("network.check")
    }

    private var connectivityComparison: some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceM) {
            comparisonHeading
            FlowLayout(spacing: SharedTokens.spaceM) {
                comparisonAction
                ProbeModeSelection(
                    selection: Binding(get: { model.probeMode }, set: { model.setProbeMode($0) }),
                    accessibilityIdentifier: "network.probeMode"
                )
            }
            connectivityTable
            Text(SharedCopy.t("env.pathComparisonNote"))
                .font(AppFont.callout)
                .foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
        }
        .padding(.horizontal, SharedTokens.spaceS)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private var comparisonHeading: some View {
        HStack(spacing: SharedTokens.spaceXs) {
            Text(SharedCopy.t("env.pathComparison"))
                .font(AppFont.callout.weight(.semibold))
                .accessibilityAddTraits(.isHeader)
            InfoButton(topic: "networkComparison")
                .accessibilityIdentifier("network.comparison.info")
            Spacer(minLength: 0)
        }
    }

    private var connectivityTable: some View {
        Grid(alignment: .leading, horizontalSpacing: SharedTokens.spaceM, verticalSpacing: SharedTokens.spaceM) {
            GridRow(alignment: .top) {
                Color.clear.frame(width: 0, height: 1).accessibilityHidden(true)
                pathHeading("env.systemProbe", checkedAt: model.systemConnectivity == nil ? nil : model.systemConnectivityCheckedAt,
                            running: model.systemConnectivityChecking)
                pathHeading("env.physicalProbe", checkedAt: model.lastInternetCheck == nil ? nil : model.lastCheckedAt,
                            running: model.physicalConnectivityChecking)
            }
            Divider().gridCellUnsizedAxes(.horizontal)
            connectivityRow("records.detail.apple", system: model.systemConnectivity?.appleResult,
                            physical: model.lastInternetCheck?.base.appleResult)
            Divider().gridCellUnsizedAxes(.horizontal)
            connectivityRow("records.detail.microsoft", system: model.systemConnectivity?.microsoftResult,
                            physical: model.lastInternetCheck?.base.microsoftResult)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .accessibilityIdentifier("network.comparison")
    }

    private func pathHeading(_ key: String, checkedAt: Date?, running: Bool) -> some View {
        VStack(alignment: .leading, spacing: SharedTokens.spaceXs) {
            Text(SharedCopy.t(key)).font(AppFont.callout.weight(.semibold))
            if !running, let checkedAt {
                Text(checkedAt.formatted(date: .omitted, time: .standard)).monospacedDigit()
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
            }
        }
        .fixedSize(horizontal: false, vertical: true)
        .frame(maxWidth: .infinity, alignment: .leading)
    }

    private func connectivityRow(_ key: String, system: ConnectivityEndpointResult?,
                                 physical: ConnectivityEndpointResult?) -> some View {
        GridRow(alignment: .top) {
            Text(SharedCopy.t(key)).font(AppFont.callout.weight(.medium)).fixedSize()
            endpointResult(system, running: model.systemConnectivityChecking)
                .accessibilityLabel(SharedCopy.t(key) + "，" + SharedCopy.t("env.systemProbe") + "，"
                    + endpointText(system, running: model.systemConnectivityChecking))
            endpointResult(physical, running: model.physicalConnectivityChecking)
                .accessibilityLabel(SharedCopy.t(key) + "，" + SharedCopy.t("env.physicalProbe") + "，"
                    + endpointText(physical, running: model.physicalConnectivityChecking))
        }
    }

    private func endpointText(_ result: ConnectivityEndpointResult?, running: Bool) -> String {
        if running { return SharedCopy.t("dashboard.checking") }
        guard let result else { return SharedCopy.t("compat.result.notRun") }
        return result.state == .notCompleted ? SharedCopy.t("dashboard.notWaited") : result.summary
    }

    private func endpointResult(_ result: ConnectivityEndpointResult?, running: Bool) -> some View {
        Text(endpointText(result, running: running))
            .font(AppFont.body)
            .foregroundStyle(result?.succeeded == true && !running ? Color.tone("success") : Color.token("textPrimary"))
            .fixedSize(horizontal: false, vertical: true)
            .frame(maxWidth: .infinity, alignment: .leading)
    }

}

struct HelpSheet: View {
    @ObservedObject var disclosure: HelpDisclosureState
    private let faqs = ["wifi", "cooldown", "noInternet", "rejected", "deviceLimit", "vpn", "nonCampus", "dorm", "cleanup", "official"]
    private let linkGroups: [(title: String, keys: [String])] = [
        ("help.links.account", ["activation", "forgot", "identity", "self"]),
        ("help.links.guides", ["teachingGuide", "library", "dormAccount", "dormFAQ"]),
        ("help.links.support", ["nc", "download", "contact"]),
    ]

    var body: some View {
        SheetPageScroll {
            QuickStartHelpView(expanded: $disclosure.firstUseExpanded)
            Card(padding: 0) {
                VStack(alignment: .leading, spacing: 0) {
                    SheetSectionHeading(icon: "help", title: SharedCopy.t("help.faqTitle"))
                        .padding(.horizontal, SharedTokens.spaceL)
                        .padding(.top, SharedTokens.spaceL)
                        .padding(.bottom, SharedTokens.spaceM)
                    ForEach(faqs, id: \.self) { key in
                        DisclosureGroup(isExpanded: disclosure.faq(key)) {
                            Text(SharedCopy.t("help.faq.\(key).a"))
                                .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                                .fixedSize(horizontal: false, vertical: true)
                                .frame(maxWidth: .infinity, alignment: .leading)
                                .textSelection(.enabled)
                        } label: {
                            Text(SharedCopy.t("help.faq.\(key).q"))
                                .font(AppFont.callout.weight(.medium))
                                .fixedSize(horizontal: false, vertical: true)
                        }
                        .disclosureGroupStyle(SheetFAQStyle())
                        .accessibilityIdentifier("help.faq." + key)
                        if key != faqs.last {
                            Divider().padding(.horizontal, SharedTokens.spaceL)
                        }
                    }
                }.padding(.bottom, SharedTokens.spaceXs)
            }

            Card(padding: SharedTokens.spaceL) {
                SheetSectionHeading(icon: "globe", title: SharedCopy.t("help.linksTitle"))
                ForEach(linkGroups, id: \.title) { group in
                    VStack(alignment: .leading, spacing: SharedTokens.spaceXs) {
                        Text(SharedCopy.t(group.title))
                            .font(AppFont.caption.weight(.semibold))
                            .foregroundStyle(Color.token("textSecondary"))
                            .accessibilityAddTraits(.isHeader)
                        FlowLayout(spacing: SharedTokens.spaceM) {
                            ForEach(group.keys, id: \.self) { key in
                                if let url = OfficialLinks.url(key) {
                                    SheetExternalLinkRow(title: SharedCopy.t("link.\(key)"), url: url)
                                        .accessibilityIdentifier("help.link." + key)
                                }
                            }
                        }
                        .frame(maxWidth: .infinity, alignment: .leading)
                    }
                    if group.title != linkGroups.last?.title { Divider() }
                }
                Text(SharedCopy.t("link.leaveNote"))
                    .font(AppFont.caption)
                    .foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
            }
        }
    }
}

struct AboutSheet: View {
    @State private var emailCopied = false
    @State private var emailExampleExpanded = false
    private var version: String {
        SharedCopy.f("about.version", ["version": AppBuildInfo.version])
    }

    var body: some View {
        SheetPageScroll {
            Card(padding: SharedTokens.spaceL) {
                HStack(spacing: SharedTokens.spaceM) {
                    Image("AppIconDisplay").resizable().frame(width: 48, height: 48).accessibilityHidden(true)
                    VStack(alignment: .leading, spacing: SharedTokens.spaceXs) {
                        Text(SharedCopy.t("about.productName")).font(AppFont.title)
                        Text(SharedCopy.t("app.tagline"))
                            .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                        Text(version)
                            .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                            .accessibilityIdentifier("about.version")
                    }
                    Spacer(minLength: 0)
                }
                Divider()
                Text(SharedCopy.t("app.unofficial"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
            }

            Card(padding: SharedTokens.spaceL) {
                SheetSectionHeading(icon: "globe", title: SharedCopy.t("about.developer.title"))
                Text(SharedCopy.t("about.developer.description"))
                    .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                if let url = URL(string: SharedLinks.projectURL) {
                    SheetExternalLinkRow(title: SharedLinks.projectURL, url: url)
                        .accessibilityIdentifier("about.project")
                        .help(SharedLinks.projectURL)
                }
                Text(SharedCopy.t("about.project.star"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
            }

            Card(padding: SharedTokens.spaceL) {
                SheetSectionHeading(icon: "user", title: SharedCopy.t("about.contact.title"))
                Text(SharedCopy.t("about.feedback.detail"))
                    .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                Text(SharedLinks.feedbackEmail).font(AppFont.callout).textSelection(.enabled)
                    .accessibilityIdentifier("about.contact.email")
                Button(SharedCopy.t(emailCopied ? "action.copied" : "about.feedback.copyEmail")) {
                    Clipboard.copy(SharedLinks.feedbackEmail); emailCopied = true
                }.buttonStyle(.bordered).accessibilityIdentifier("about.feedback.copyEmail")
                Text(SharedCopy.t("about.feedback.subject"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                Text(SharedCopy.t("about.feedback.faultHint"))
                    .font(AppFont.caption).foregroundStyle(Color.token("textSecondary"))
                    .fixedSize(horizontal: false, vertical: true)
                DisclosureGroup(isExpanded: $emailExampleExpanded) {
                    Text(SharedCopy.t("about.feedback.example"))
                        .font(AppFont.callout).textSelection(.enabled)
                        .fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("about.contact.example.body")
                } label: {
                    Text(SharedCopy.t("about.feedback.exampleTitle"))
                        .font(AppFont.callout.weight(.medium))
                        .accessibilityIdentifier("about.feedback.example")
                }.disclosureGroupStyle(FullRowDisclosureStyle())
            }

            Card(padding: SharedTokens.spaceL) { OpenSourceLicensesView() }
            AccountStorageSection()
        }
    }
}

/// Keep live account status separate from the static license text.
private struct AccountStorageSection: View {
    @EnvironmentObject private var model: AppModel
    @State private var confirmingAccountDeletion = false

    var body: some View {
        Card(padding: SharedTokens.spaceL) {
            SheetSectionHeading(icon: "lock", title: SharedCopy.t("about.storage.title"))
            Text(SharedCopy.t("about.storage.body"))
                .font(AppFont.callout).foregroundStyle(Color.token("textSecondary"))
                .fixedSize(horizontal: false, vertical: true)
                .textSelection(.enabled)
            Button(SharedCopy.t("account.delete"), role: .destructive) { confirmingAccountDeletion = true }
                .buttonStyle(.bordered)
                .disabled(model.isMaintaining || model.sessionReadOnly || model.credentialsDeletionInProgress)
                .accessibilityIdentifier("account.delete")
            if model.credentialsDeletionInProgress {
                ProgressView(SharedCopy.t("account.deleting")).font(AppFont.caption)
            }
            if let message = model.credentialsDeletionMessage {
                Text(message).font(AppFont.caption)
                    .foregroundStyle(model.credentialsDeletionFailed ? Color.token("warning") : Color.token("textSecondary"))
                    .accessibilityIdentifier("account.delete.result")
            }
        }
        .alert(SharedCopy.t("account.delete"), isPresented: $confirmingAccountDeletion) {
            Button(SharedCopy.t("account.delete"), role: .destructive) { Task { await model.deleteSavedCredentials() } }
            Button(SharedCopy.t("action.cancel"), role: .cancel) {}
        } message: { Text(SharedCopy.t("account.deleteDetail")) }
    }
}

private struct SheetPageScroll<Content: View>: View {
    @ViewBuilder var content: Content

    var body: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: SharedTokens.spaceL) { content }
                .frame(maxWidth: 520, alignment: .leading)
                .padding(SharedTokens.spaceXl)
                .frame(maxWidth: .infinity, alignment: .top)
        }
        .background(Color.token("background"))
    }
}

private struct SheetSectionHeading: View {
    let icon: String
    let title: String

    var body: some View {
        HStack(spacing: SharedTokens.spaceS) {
            AppIcon(name: icon, size: 20, color: .token("accent"))
            Text(title).font(AppFont.headline)
        }
        .foregroundStyle(Color.token("textPrimary"))
        .accessibilityAddTraits(.isHeader)
    }
}

private struct SheetFAQStyle: DisclosureGroupStyle {
    func makeBody(configuration: Configuration) -> some View {
        VStack(alignment: .leading, spacing: 0) {
            Button { configuration.isExpanded.toggle() } label: {
                HStack(spacing: SharedTokens.spaceM) {
                    configuration.label
                    Spacer(minLength: 0)
                    AppIcon(name: configuration.isExpanded ? "chevron-down" : "chevron-right", size: SharedTokens.sizeSheetAccessoryIcon,
                            color: .token("textSecondary"))
                }
                .multilineTextAlignment(.leading)
                .foregroundStyle(Color.token("textPrimary"))
                .padding(.horizontal, SharedTokens.spaceL)
                .padding(.vertical, SharedTokens.spaceXs)
                .frame(maxWidth: .infinity, minHeight: SharedTokens.sizeMinTarget, alignment: .leading)
                .contentShape(Rectangle())
            }
            .buttonStyle(.plain)
            .accessibilityValue(SharedCopy.t(configuration.isExpanded ? "disclosure.expanded" : "disclosure.collapsed"))
            if configuration.isExpanded {
                configuration.content
                    .padding(.horizontal, SharedTokens.spaceL)
                    .padding(.bottom, SharedTokens.spaceM)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

private struct SheetExternalLinkRow: View {
    let title: String
    let url: URL
    @Environment(\.openURL) private var openURL

    var body: some View {
        Button { openURL(url) } label: {
            HStack(spacing: SharedTokens.spaceXs) {
                Text(title).fixedSize(horizontal: false, vertical: true)
                AppIcon(name: "external-link", size: SharedTokens.sizeSheetAccessoryIcon, color: .token("accent"))
            }
            .font(AppFont.callout.weight(.medium))
            .multilineTextAlignment(.leading)
            .foregroundStyle(Color.token("accent"))
            .padding(.horizontal, SharedTokens.spaceXs)
            .frame(minHeight: SharedTokens.sizeMinTarget, alignment: .leading)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityAddTraits(.isLink)
    }
}
#endif
