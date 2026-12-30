#if os(macOS)
import SwiftUI
import AppKit

struct PanelHelp: View {
    @ObservedObject var session: PanelSession
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    @State private var collapsedMatches = Set<String>()
    private static let questions = [
        (SharedCopy.t("workspace.panel.why"), SharedCopy.t("workspace.panel.explain")),
        (SharedCopy.t("workspace.panel.hotspot"), SharedCopy.t("workspace.panel.hotspotExplain")),
        (SharedCopy.t("workspace.panel.whyTrust"), SharedCopy.t("workspace.panel.trustExplain")),
        (SharedCopy.t("status.rejected.headline"), SharedCopy.t("workspace.panel.rejectionHelp")),
        (SharedCopy.t("workspace.panel.uncertain"), SharedCopy.t("workspace.panel.uncertainHelp")),
        (SharedCopy.t("workspace.panel.proxyHelp"), SharedCopy.t("workspace.panel.proxyDetail")),
        (SharedCopy.t("workspace.panel.offlineHelp"), SharedCopy.t("workspace.panel.offlineDetail")),
        (SharedCopy.t("workspace.panel.concurrency"), SharedCopy.t("workspace.panel.concurrencyDetail")),
        (SharedCopy.t("workspace.panel.closeHelp"), SharedCopy.t("workspace.panel.closeDetail")),
        (SharedCopy.t("workspace.panel.detachHelp"), SharedCopy.t("workspace.panel.detachDetail")),
        (SharedCopy.t("workspace.panel.privacy"), SharedCopy.t("workspace.panel.privacyDetail")),
        (SharedCopy.t("workspace.panel.historyHelp"), SharedCopy.t("workspace.panel.historyDetail"))
    ]
    private static let shortcuts = [
        ("⌘R", SharedCopy.t("workspace.panel.check")), ("⌥⌘R", SharedCopy.t("probe.complete.title")), ("⌘L", SharedCopy.t("workspace.panel.signIn")), ("⌘Y", SharedCopy.t("workspace.panel.history")),
        ("⌘I", SharedCopy.t("connection.tile.network")), ("⌘F", SharedCopy.t("workspace.panel.search")), ("⌘,", SharedCopy.t("nav.settings")), ("⌘W", SharedCopy.t("action.close")), ("esc", SharedCopy.t("workspace.panel.stopClose"))
    ]
    private static let links = ["activation", "forgot", "self", "nc", "identity", "teachingGuide", "library", "dormAccount", "dormFAQ", "download", "contact"]

    var body: some View {
        @Bindable var state = session.preferences
        let query = state.helpSearch.trimmingCharacters(in: .whitespacesAndNewlines)
        let list = Self.questions.filter { query.isEmpty || ($0.0 + $0.1).localizedCaseInsensitiveContains(query) }
        VStack(spacing: 0) {
            HStack(spacing: 10) {
                Text(SharedCopy.t("action.help")).panelFont(13, weight: .semibold)
                Spacer()
                HStack(spacing: 5) {
                    PanelIcon(.search, size: 13).foregroundStyle(Color.panelMuted)
                    let placeholder = SharedCopy.t("workspace.panel.searchHelp")
                    TextField(placeholder, text: $state.helpSearch, prompt: Text(placeholder).foregroundColor(.panelFaint))
                        .textFieldStyle(.plain)
                        .onChange(of: query) { collapsedMatches.removeAll() }
                        .accessibilityIdentifier("help.search")
                    if !query.isEmpty { SmallSymbol(symbol: .close, title: SharedCopy.t("workspace.panel.clear"), size: 12) { state.helpSearch = "" } }
                }
                .padding(.horizontal, 6).frame(width: 170, height: 24)
                .background(Color.panelFill, in: RoundedRectangle(cornerRadius: 6))
            }
            .padding(.leading, 82).padding(.trailing, 12).frame(height: 40)
            Divider()
            ScrollView {
                VStack(alignment: .leading, spacing: 0) {
                    if query.isEmpty {
                        heading(SharedCopy.t("workspace.panel.intro"))
                        Text(SharedCopy.t("workspace.panel.steps"))
                            .fixedSize(horizontal: false, vertical: true).lineSpacing(3).foregroundStyle(Color.panelMuted)
                    }
                    heading(query.isEmpty ? SharedCopy.t("help.faqTitle") : SharedCopy.t("workspace.panel.searchResults")).padding(.top, query.isEmpty ? 16 : 2)
                    if list.isEmpty { Text(SharedCopy.t("workspace.panel.noResult")).foregroundStyle(Color.panelMuted).padding(.vertical, 6) }
                    ForEach(list, id: \.0) { item in
                        let open = query.isEmpty ? state.expandedHelp.contains(item.0) : !collapsedMatches.contains(item.0)
                        Button {
                            if !query.isEmpty {
                                if open { collapsedMatches.insert(item.0) }
                                else { collapsedMatches.remove(item.0) }
                            } else if open { state.expandedHelp.remove(item.0) }
                            else { state.expandedHelp.insert(item.0) }
                        } label: {
                            HStack(spacing: 6) {
                                PanelIcon(.right, size: 8)
                                    .foregroundStyle(Color.panelMuted).frame(width: 8)
                                    .rotationEffect(.degrees(open ? 90 : 0))
                                    .animation(reduceMotion ? nil : PanelEase.move(0.18), value: open)
                                Text(item.0)
                            }
                            .frame(maxWidth: .infinity, minHeight: 25, alignment: .leading)
                            .contentShape(Rectangle())
                        }
                        .buttonStyle(.plain)
                        .geometryGroup()
                        .accessibilityValue(open ? SharedCopy.t("disclosure.expanded") : SharedCopy.t("disclosure.collapsed"))
                        VStack(alignment: .leading, spacing: 0) {
                            if open {
                                Text(item.1).fixedSize(horizontal: false, vertical: true)
                                    .foregroundStyle(Color.panelMuted).lineSpacing(3).panelFont(12)
                                    .padding(.leading, 14).padding(.bottom, 8).textSelection(.enabled)
                                    .panelFade().transition(.identity)
                            }
                        }
                        .frame(maxWidth: .infinity, alignment: .topLeading)
                        .clipped()
                        .geometryGroup()
                    }
                    if query.isEmpty {
                        heading(SharedCopy.t("workspace.panel.shortcuts")).padding(.top, 16)
                        Grid(alignment: .leading, horizontalSpacing: 9, verticalSpacing: 6) {
                            ForEach(0..<5, id: \.self) { i in
                                GridRow {
                                    keyPair(i)
                                    if i + 5 < Self.shortcuts.count { keyPair(i + 5) }
                                    else { Color.clear.frame(height: 1).gridCellColumns(2) }
                                }
                            }
                        }
                        .panelFont(12)
                        heading(SharedCopy.t("workspace.panel.school")).padding(.top, 16)
                        ForEach(Self.links, id: \.self) { key in
                            if let url = OfficialLinks.url(key) {
                                Link(destination: url) {
                                    HStack {
                                        Text(SharedCopy.t("link." + key))
                                        Spacer()
                                        Text(url.host ?? "").panelFont(11).foregroundStyle(Color.panelMuted)
                                        PanelIcon(.external, size: 10)
                                    }.frame(minHeight: 25).contentShape(Rectangle())
                                }
                                .buttonStyle(.plain).accessibilityIdentifier("help.link." + key)
                            }
                        }
                    }
                }
                .frame(maxWidth: .infinity, alignment: .leading)
                .animation(reduceMotion ? nil : PanelEase.move(PanelWindowMotion.panelDuration), value: state.expandedHelp)
                .animation(reduceMotion ? nil : PanelEase.move(PanelWindowMotion.panelDuration), value: collapsedMatches)
                .padding(.horizontal, 20).padding(.top, 6).padding(.bottom, 22)
            }
            .frame(height: 439)
        }
    }

    private func heading(_ title: String) -> some View {
        Text(title).panelFont(13, weight: .semibold).accessibilityAddTraits(.isHeader).padding(.bottom, 4)
    }
    @ViewBuilder private func keyPair(_ i: Int) -> some View {
        let entry = Self.shortcuts[i]
        Text(entry.0).monospacedDigit().foregroundStyle(Color.panelMuted).gridColumnAlignment(.trailing)
        Text(entry.1).frame(minWidth: 95, alignment: .leading)
    }
}

struct PanelAbout: View {
    @ObservedObject var session: PanelSession
    @State private var mailCopied = false
    private var palette = PanelPalette()
    private let licenses = OpenSourceLicenses.documents()

    var body: some View {
        @Bindable var state = session.preferences
        VStack(spacing: 0) {
            Image(nsImage: NSApp.applicationIconImage)
                .resizable().frame(width: 72, height: 72).accessibilityHidden(true)
            Text(SharedCopy.t("app.name")).panelFont(15, weight: .semibold).padding(.top, 12)
            Text(SharedCopy.f("about.version", ["version": AppBuildInfo.version])).monospacedDigit()
                .foregroundStyle(Color.panelMuted).panelFont(11).padding(.top, 3)
            Text(SharedCopy.t("workspace.panel.about"))
                .panelFont(11).foregroundStyle(Color.panelMuted)
                .multilineTextAlignment(.center).fixedSize(horizontal: false, vertical: true).padding(.top, 3)
            Text(SharedCopy.t("workspace.panel.author"))
                .panelFont(12, weight: .medium).padding(.top, 12)
                .accessibilityIdentifier("about.author")
            if let url = URL(string: SharedLinks.projectURL) {
                Link(destination: url) {
                    HStack(spacing: 3) {
                        Text(SharedCopy.t("workspace.panel.project"))
                        Image(systemName: "arrow.up.right").imageScale(.small).accessibilityHidden(true)
                    }
                    .panelFont(12).foregroundStyle(palette.accentText)
                    .frame(minHeight: 24).contentShape(Rectangle())
                }
                .buttonStyle(.link).help(SharedLinks.projectURL)
                .accessibilityIdentifier("about.project")
            }
            HStack(spacing: 7) {
                Button {
                    Clipboard.copy(SharedLinks.feedbackEmail)
                    mailCopied = true
                } label: {
                    PanelCopyLabel(title: SharedCopy.t("workspace.panel.contact"), copied: mailCopied)
                }
                .task(id: mailCopied) {
                    guard mailCopied else { return }
                    do { try await Task.sleep(for: .seconds(1.5)) } catch { return }
                    if !Task.isCancelled { mailCopied = false }
                }
                .help(SharedCopy.t("about.feedback.copyEmail") + " " + SharedLinks.feedbackEmail)
                Button(SharedCopy.t("workspace.panel.license")) { state.licenseSelection = state.licenseSelection == nil ? licenses.first?.id : nil }
                    .accessibilityIdentifier("about.license")
            }
            .buttonStyle(PanelButtonStyle()).padding(.top, 9)
            OpenSourceLicensesView(selectedID: $state.licenseSelection)
        }
        .padding(.horizontal, 20).padding(.top, 40).padding(.bottom, 18)
    }
}
#endif
