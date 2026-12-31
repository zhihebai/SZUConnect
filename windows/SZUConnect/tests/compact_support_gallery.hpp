#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

void support_help_gallery(View& view) {
    auto& ui = view.ui;
    ui = {};
    ui.compact = true;
    ui.tool = "help";
    const auto show = [&](const std::string& name, const std::string& anchor = {}) {
        view.render("gallery-help-" + name, 460, 540, false, 192, 1, false, anchor);
    };
    const auto check_intro = [&] {
        const auto heading = view.widget("help.quickStart").rect;
        const auto& overview = view.widget("help.overview");
        const auto& steps = view.widget("help.quickStart.disclosure");
        view.hidden("help.quickStart.tutorial");
        require(heading.top == view.widget("help.search").rect.bottom + 16 &&
                heading.left == view.widget("help.faqTitle").rect.left &&
                overview.rect.top == std::round(heading.bottom) + 7,
                "intro aligns to the other section headings below the fixed search field");
        require(steps.rect.top - overview.rect.bottom >= 11.5f,
                "multiline introduction keeps its gap before the steps");
        require(!steps.checked, "step-by-step help starts collapsed");
    };
    view.render("gallery-help-start-large", 460, 540, false, 192, 2);
    check_intro();
    show("start-short");
    check_intro();
    view.render("gallery-help-start", 460, 600);
    check_intro();
    const auto intro_heading = view.widget("help.quickStart").rect;
    const auto& field = view.widget("help.search");
    require(!field.scrolls && field.compact && field.rect.left == 20 && field.rect.right == 440 &&
            field.rect.top == 36 && field.rect.bottom == 68, "fixed help search");
    view.click("help.faq.nonCampus");
    show("hotspot");
    view.render("gallery-help-hotspot-dark", 460, 540, true);
    view.widget("help.faq.nonCampus.answer");
    view.click("help.faq.nonCampus");
    std::vector<std::string> questions;
    for (const auto& w : view.host.scene.widgets)
        if (w.role == Role::button && w.id.starts_with("help.faq.")) questions.push_back(w.id);
    require(questions.size() >= 19 && questions.front() == "help.faq.autoLogin" &&
            questions[1] == "help.faq.nonCampus", "include all help questions");
    view.click("help.quickStart.disclosure");
    show("first-steps");
    view.widget("help.quickStart.step.0.title");
    view.hidden("help.quickStart.tutorial");
    show("first-steps-end", "help.quickStart.step.3.title");
    const auto& memory = view.widget("help.quickStart.step.3.detail").text;
    require(memory.find(T("fluent.network.allow")) != memory.npos &&
            memory.find(T("settings.guard.title")) != memory.npos,
            "network guidance includes both conditional and disclosure actions");
    for (const auto& body : {view.widget("help.quickStart.step.5.detail").text,
                             T("guide.wifi.body"), T("help.faq.wifi.a")})
        require(body.find(T("fluent.find")) != body.npos &&
                body.find(T("fluent.network.keep")) != body.npos,
                "each Wi-Fi guide names the automatic search switch and per-network menu item");
    view.click("help.quickStart.disclosure");
    show("questions", "help.faqTitle");
    for (const auto& id : questions) {
        view.click(id);
        show("faq-" + id.substr(sizeof("help.faq.") - 1), id);
        const auto& answer = view.widget(id + ".answer");
        require(answer.rect.top >= view.widget(id).rect.bottom + 2,
                "the answer begins below the clickable question " + id);
        const auto& widgets = view.host.scene.widgets;
        require(std::count_if(widgets.begin(), widgets.end(), [&](const Widget& w) {
                    return w.tone == "helpAnswer" && w.anchor == answer.anchor && !w.focusable &&
                           w.rect.top + 2 == answer.rect.top && w.rect.bottom >= answer.rect.bottom &&
                           w.rect.right - answer.rect.right == 40;
                }) == 1, "one inset answer layer follows its disclosure " + id);
        const auto visible = view.host.scene.visible_rect(answer);
        const auto clip = view.host.scene.viewport(answer);
        require(!answer.text.empty() && visible.top >= clip.top - .5f && visible.bottom <= clip.bottom + .5f,
                "complete answer in help gallery " + id);
        view.click(id);
        view.layout(460, 540);
    }
    show("shortcuts", "help.shortcuts");
    show("campus-links", "help.links.account");
    for (const auto* link : {"activation", "forgot", "identity", "self", "teachingGuide", "library",
                              "dormAccount", "dormFAQ", "nc", "download", "contact"}) {
        const auto id = std::string("help.link.") + link;
        const auto& target = view.widget(id);
        require(target.role == Role::link, "campus resource link");
        const auto& title = view.widget(id + ".row");
        const auto& address = view.widget(id + ".row.detail");
        require(!address.text.empty() && target.detail.find(address.text) != target.detail.npos &&
                address.rect.left == title.rect.left && address.rect.top >= title.rect.bottom &&
                address.rect.bottom <= target.rect.bottom, "campus domain sits below its title inside one link");
    }
    ui.help_search = L"TUN";
    show("search-match");
    const auto results_heading = view.widget("help.search.results").rect;
    require(results_heading.top == intro_heading.top && results_heading.left == intro_heading.left,
            "searching keeps the first visible heading at the same position");
    view.widget("help.faq.vpn.answer");
    view.click("help.faq.vpn");
    show("search-collapsed");
    view.hidden("help.faq.vpn.answer");
    require(std::none_of(view.host.scene.widgets.begin(), view.host.scene.widgets.end(), [](const Widget& w) {
                return w.tone == "helpAnswer" && w.anchor == "help.faq.vpn.body";
            }), "collapsing a search answer removes its background");
    ui.collapsed_help_matches.clear();
    ui.help_search = L"邮箱";
    show("feedback");
    require(!view.widget("about.feedback.copy").enabled &&
            view.widget("about.feedback.email").text == win::widen(links::kFeedbackEmail), "public project email");
    view.click("about.feedback.example");
    ui.copied = "about.feedback.copy";
    show("feedback-example");
    view.widget("about.feedback.example.body");
    ui.copied.clear();
    ui.help_search = L"未收录的测试问题";
    show("search-empty");
    require(view.widget("help.search.empty").role == Role::status, "empty help result");
    view.hidden("help.faq.vpn");
}

void support_about_gallery(View& view) {
    auto& ui = view.ui;
    ui = {};
    ui.compact = true;
    ui.tool = "about";
    const auto show = [&](const std::string& name, const std::string& anchor = {}) {
        view.render("gallery-about-" + name, 320, ui.licenses_expanded ? 490.f : 318.f, false, 192, 1, false, anchor);
    };
    show("product");
    const auto& project_link = view.widget("about.project");
    require(view.widget("about.product").text == T("app.name") &&
            view.widget("about.version").text == F("about.version", {{"version", kVersion}}) &&
            project_link.role == Role::link, "product version and project home");
    require(project_link.control == CompactControl::link && project_link.focusable && project_link.action &&
            project_link.rect.left + project_link.rect.right == 320 && project_link.detail == win::widen(links::kProjectUrl),
            "centered, focusable project link uses the inline hover treatment");
    const auto summary = view.context.app.diagnostic_summary_text();
    const auto report = json::parse(view.context.app.diagnostic_export_text());
    const auto* product = report ? report->find("app") : nullptr;
    require(summary.starts_with(U("app.name") + " " + kVersion + " ") && product &&
            product->string_at("version") == kVersion && product->string_at("build") == kBuild,
            "About, diagnostic summary and exported report share the Windows version");
    const auto email = view.widget("about.feedback.copy").rect;
    const auto license = view.widget("about.licenses.disclosure").rect;
    require(email.top == license.top && email.bottom == license.bottom &&
            license.left - email.right == 7 && email.left + license.right == 320 &&
            license.bottom <= 300, "compact centered About actions");
    require(!view.widget("about.feedback.copy").enabled, "isolated email copy");
    view.render("gallery-about-product-dark", 320, 318, true);
    ui.copied = "about.feedback.copy";
    show("feedback-copied");
    require(view.widget("about.feedback.copy").text == T("action.copied") &&
            view.widget("about.feedback.copy").rect.left == email.left &&
            view.widget("about.licenses.disclosure").rect.right == license.right, "stable copied action widths");
    ui.copied.clear();
    view.click("about.licenses.disclosure");
    show("licenses");
    for (const auto& doc : license_documents()) {
        const std::string id = doc.id;
        const auto header = "about.license." + id;
        const auto copy_id = "about.license.copy." + id;
        view.click(header);
        if (id == "project") ui.copied = copy_id;
        show("license-" + id, header);
        require(!doc.text.empty() && view.widget("about.license.text." + id).text == win::widen(doc.text) &&
                !view.widget(copy_id).enabled, "offline license content and isolated copy " + id);
        ui.copied.clear();
        view.click(header);
        view.layout(320, 490);
    }
    view.click("about.licenses.disclosure");
    view.render("gallery-about-large", 320, 490, false, 192, 1.5f);
    view.render("gallery-about-narrow", 264, 490, true, 192, 2);
    const auto& description = view.widget("about.shortDescription");
    const auto& project = view.widget("about.project");
    require(view.canvas.inspect_text_layout_for_testing(description.text, description.style,
                description.rect.right - description.rect.left).lines == 2 &&
            view.canvas.inspect_text_layout_for_testing(project.text, TextStyle::body,
                project.rect.right - project.rect.left - 16).lines == 1 &&
            project.detail == win::widen(links::kProjectUrl), "group narrow About text and preserve the full project link");
    view.hidden("about.licenses");
}

void support_data_gallery(View& view) {
    auto& ui = view.ui;
    ui = {};
    ui.compact = true;
    ui.page = Page::settings;
    ui.tool = "settings";
    ui.settings_tab = 2;
    const auto show = [&](const std::string& name, const std::string& anchor = {}) {
        view.render("gallery-data-" + name, 460, 560, false, 192, 1, false, anchor);
    };
    show("storage", "settings.deleteAccount");
    require(!view.widget("settings.uninstall").enabled, "isolated uninstaller");
    ui.overlays = {"accountDelete"};
    show("delete-confirm");
    require(view.widget("account.deleteConfirm").enabled == view.context.app.can_delete_account() &&
            view.host.scene.focus_order().front()->id == "account.deleteCancel", "safe default for removal");
    ui.account_feedback = "account.deleteFailed";
    ui.delete_draft_revision = view.context.app.draft_revision() + 1;
    show("delete-failed");
    const auto& cancel = view.widget("account.deleteCancel");
    const auto& confirm = view.widget("account.deleteConfirm");
    const auto focus = view.host.scene.focus_order();
    require(focus.size() == 1 && focus.front()->id == cancel.id && !confirm.enabled &&
            std::none_of(view.host.scene.widgets.begin(), view.host.scene.widgets.end(),
                         [](const Widget& w) { return w.text == T("settings.account.changed"); }) &&
            confirm.button == ButtonStyle::secondary && cancel.button == ButtonStyle::secondary &&
            confirm.rect.right + 8 == cancel.rect.left && !confirm.scrolls && !cancel.scrolls &&
            view.widget("sheet.title").text == T("compact.delete.title"), "safe account removal actions");
    const auto stale_cancel = cancel.action;
    ui.begin_confirmation();
    stale_cancel();
    require(!ui.overlays.empty() && ui.overlays.back() == "accountDelete", "stale cancellation is inert");
    view.render("gallery-data-delete-short", 380, 250, false, 192, 2, false, "account.deleteCancel");
    require(view.widget("account.deleteCancel").scrolls &&
            view.host.scene.focus_order().front()->id == "account.deleteCancel", "short account confirmation remains cancellable");
    ui.account_feedback.clear();
    ui.delete_draft_revision = view.context.app.draft_revision() + 1;
    show("delete-changed");
    require(!view.widget("account.deleteConfirm").enabled, "stale deletion disabled");
    ui.overlays.clear();
    ui.account_feedback = "account.deleted";
    show("deleted", "settings.deleteAccount");
    ui.account_feedback.clear();
    ui.uninstall_feedback = "uninstall.notInstalled";
    show("uninstall-missing", "settings.uninstall");
    ui.uninstall_feedback = "uninstall.failed";
    show("uninstall-failed", "settings.uninstall");
}

void compact_install_checks(View& host) {
    View view(host.context.app, host.context.hwnd, host.imaging, host.output);
    auto& ui = view.ui;
    ui.tool = "settings";
    ui.page = Page::settings;
    ui.settings_tab = 2;
    ui.update_available = ui.update_can_install = true;
    ui.update_offer_id = 7;
    ui.update_version = L"1.2.99";
    ui.update_message = F("update.available", {{"version", "1.2.99"}});
    ui.update_notes = L"改进断线后的联网检测。\n修复设置窗口在大字号下的显示问题。";
    const auto button = "settings.updates.install";
    int attempts = 0;
    view.context.install_update = [&](const std::wstring& version, std::uint64_t offer) {
        require(version == L"1.2.99" && offer == 8, "only the displayed offer can be installed");
        ++attempts;
        ui.update_installing = true;
        ui.update_message = T("update.installing");
    };
    view.render("gallery-update-install", 460, 560, false, 192, 1, false, "settings.updates");
    const auto& action = view.widget(button);
    require(action.enabled && action.button == ButtonStyle::primary && action.name == T("settings.updates.install") &&
            view.widget("settings.updates.open").button == ButtonStyle::secondary &&
            view.widget("settings.updates.notes").text == ui.update_notes &&
            view.widget("settings.updates.row").text.find(ui.update_version) != ui.update_version.npos &&
            view.widget("settings.updates.notes").rect.bottom <= action.rect.top && !attempts,
            "notes and target version precede a single explicit install action");
    const auto previous = action.action;
    ui.update_checking = true;
    previous();
    ui.update_checking = false;
    ui.update_can_install = false;
    previous();
    ui.update_can_install = true;
    ui.update_version = L"1.3.0";
    previous();
    ui.update_version = L"1.2.99";
    ui.settings_tab = 0;
    previous();
    ui.settings_tab = 2;
    ui.overlays.push_back("settingsDirty");
    previous();
    ui.overlays.clear();
    ++ui.update_offer_id;
    previous();
    require(!attempts, "checking, missing proof, page changes and replacement assets revoke old clicks");
    view.render("gallery-update-install-large", 460, 560, true, 192, 2, false, button);
    view.click(button);
    view.click(button);
    require(attempts == 1 && ui.update_installing && view.opened.empty(), "one affirmative UIA action starts one isolated install");
    view.render("gallery-update-installing", 460, 560, false, 192, 1, false, "settings.updates");
    require(!view.widget(button).enabled && view.widget("settings.updates.status").text == T("update.installing") &&
            !view.widget("settings.updates.open").enabled, "in-flight status disables duplicate requests");
    ui.update_installing = ui.update_can_install = false;
    ui.update_message = T("update.installStarted");
    view.layout(460, 560);
    require(!view.host.scene.find(button) && view.host.scene.find("settings.updates.open") &&
            !view.host.scene.dialog && ui.overlays.empty(), "the installer takes over without an obstructing confirmation");
}

void support_updates_gallery(View& view) {
    auto& ui = view.ui;
    const auto guide = T("help.faq.update.a");
    require(guide.find(T("settings.updates.check")) != guide.npos &&
            guide.find(T("settings.updates.install")) != guide.npos &&
            guide.find(T("settings.form.release")) != guide.npos &&
            guide.find(T("update.test")) != guide.npos &&
            guide.find(T("settings.updates.auto")) != guide.npos, "update help follows the actual settings actions");
    const std::string version = "1.2.99";
    const auto available = F("update.available", {{"version", version}});
    const auto show = [&](const std::string& name, const std::wstring& message, bool release = false,
                          bool checking = false, bool background = false) {
        ui.update_message = message;
        ui.update_checking = checking;
        ui.update_background_checking = background;
        ui.update_available = release;
        ui.update_version = release ? win::widen(version) : std::wstring{};
        const bool active = checking && !background;
        ui.page = Page::settings;
        ui.tool = "settings";
        ui.settings_tab = 2;
        view.render("gallery-update-settings-" + name, 460, 560, false, 192, 1, false, "settings.updates");
        require((view.host.scene.find("settings.updates.open") != nullptr) == release &&
                (view.host.scene.find("settings.updates.check") != nullptr) == !release, "release page stays available for manual updates");
        if (!release)
            require(!view.widget("settings.updates.check").enabled &&
                    view.widget("settings.updates.check").text == T(active ? "settings.updates.checking" : "settings.updates.check"),
                    "isolated settings update actions");
        if (release)
            require(!view.widget("settings.updates.open").enabled &&
                    view.widget("settings.updates.open").text == T("settings.form.release") &&
                    view.widget("settings.updates.notes").text == (ui.update_notes.empty() ? T("settings.updates.noNotes") : ui.update_notes),
                    "offline release notes and manual fallback");
        const auto status = !ui.copied.empty() ? T(ui.copied) :
            message.empty() ? F("fluent.version", {{"version", kVersion}}) : message;
        require(view.widget("settings.updates.status").text == status, "current version or update message");
    };
    ui = {};
    ui.compact = true;
    ui.update_preferences_writable = true;
    show("checking", {}, false, true);
    show("latest", T("update.latest"));
    show("available", available, true);
    for (const auto scale : {1.f, 1.5f, 2.f}) {
        const auto suffix = std::to_string(int(scale * 100));
        const auto sample = [&](const std::string& message) {
            ui.test_notice_feedback = message;
            view.render("gallery-notification-" + suffix + "-" + (message.empty() ? "idle" : message),
                        460, 560, scale > 1, 192, scale, false, "settings.updates");
            return view.host.scene.content_bottom();
        };
        const auto height = sample({});
        for (const auto* message : {"update.testSent", "update.testShown", "update.testBusy", "update.testFailed"}) {
            require(sample(message) == height, "notification leaves general settings height unchanged");
            const auto& feedback = view.widget("settings.updates.testResult");
            const auto& title = view.widget("settings.updates");
            const auto& button = view.widget("settings.updates.test");
            require(feedback.live && feedback.text == T(message) && feedback.rect.right < button.rect.left &&
                    feedback.rect.left > title.rect.left + view.canvas.measure(title.text, title.style, 10000).width &&
                    feedback.rect.bottom <= button.rect.bottom && view.widget("settings.updates.status").text == available,
                    "notification stays beside the action without replacing the release status");
        }
        ui.test_notice_feedback.clear();
    }
    require(!view.host.scene.find("settings.updates.install"), "an unsigned offer is web-only");
    ui.update_can_install = true;
    ui.update_notes = L"改进网络检测和重连提示。";
    show("install-failed", T("update.installFailed"), true);
    require(!view.widget("settings.updates.install").enabled, "without an install service no executable can be launched");
    ui.copied = "update.installUnsaved";
    show("install-unsaved", available, true);
    ui.copied = "update.installBusy";
    show("install-busy", available, true);
    ui.copied.clear();
    ui.update_can_install = false;
    ui.update_notes.clear();
    show("background", available, true, true, true);
    show("checking-again", {}, true, true);
    show("unverified", T("update.unverified"));
    show("failed", T("update.failed"));
    show("open-failed", T("update.openFailed"), true);
    show("save-failed", available + L"\n" + T("update.storageFailed"), true);
    ui.update_dismissed = true;
    show("dismiss-failed", available + L"\n" + T("update.dismissSessionOnly"), true);
    ui.updates_enabled = false;
    show("session-only", T("update.sessionOnly"));
    ui.update_preferences_writable = false;
    show("storage-unavailable", T("update.storageUnavailable"));
    ui = {};
    ui.compact = ui.anchored = ui.update_available = true;
    ui.update_version = win::widen(version);
    view.render("gallery-update-home-notice", 360, 0);
    require(view.widget("home.update").text.find(ui.update_version) != std::wstring::npos, "home version");
    ui.update_checking = ui.update_background_checking = true;
    view.render("gallery-update-home-rechecking", 360, 0);
    require(!view.widget("home.update.view").enabled && !view.widget("home.update.dismiss").enabled,
            "old update cannot open while checking");
    ui.update_checking = ui.update_background_checking = false;
    ui.update_dismissed = true;
    ui.copied = "home.update.dismissFailed";
    view.render("gallery-update-home-dismiss-failed", 360, 0);
    require(view.widget("home.update.feedback").text == T("update.dismissSessionOnly"), "session-only dismissal");
    ui.copied.clear();
    view.render("gallery-update-home-dismissed", 360, 0);
    view.hidden("home.update");
    view.hidden("home.update.feedback");
}

void support_guide_gallery(View& view) {
    auto& ui = view.ui;
    ui = {};
    ui.compact = ui.tutorial_visible = true;
    ui.tutorial_entered_at = AppController::wall_now();
    focus_tutorial(view.context);
    for (std::size_t i = 0; i < kGuideSteps.size(); ++i) {
        const auto name = std::string("gallery-guide-") + (i < 9 ? "0" : "") + std::to_string(i + 1) + "-" + kGuideSteps[i];
        const bool settings = tutorial_settings_tab(ui.tutorial_step) >= 0;
        ui.tool = settings ? "settings" : "";
        ui.anchored = !settings;
        const auto focus = ui.home_focus;
        const auto scroll = focus == "home.network" ? focus : std::string{};
        view.render(name, settings ? 460.f : 300.f, 0, false, 192, 1, false, scroll);
        view.hidden("tutorial.coach.title");
        if (i == 0) view.hidden("tutorial.target");
        else {
            const auto& target = view.widget("tutorial.target");
            require(!target.action && !target.focusable && target.border == "accent", "guide leaves the actual controls interactive");
        }
        if (guide_name(ui.tutorial_step) == "panel" || guide_name(ui.tutorial_step) == "marks") {
            const auto ring = view.widget("tutorial.target");
            const auto& scene = view.host.scene;
            const auto r = scene.visible_rect(ring);
            const auto clip = scene.viewport(ring);
            require(r.left >= clip.left + 1 && r.right <= clip.right - 1 &&
                    r.top >= clip.top + 1 && r.bottom <= clip.bottom - 1, "complete signal outline inside its clip");
        }
        if (!focus.empty() && focus != "page.start") view.widget(focus);
        if (std::string(kGuideSteps[i]) == "account") {
            const auto first = view.widget("account.account").rect, last = view.widget("account.password").rect;
            const auto& ring = view.widget("tutorial.target");
            require(ring.rect.top <= first.top && ring.rect.bottom >= last.bottom, "both login fields are outlined");
        }
        if (std::string(kGuideSteps[i]) == "detection" && view.context.app.last_checked()) {
            ui.tutorial_entered_at = *view.context.app.last_checked();
            view.render(name + "-done", 500, 560);
        }
        for (const float width : {218.f, 392.f, 280.f}) {
            view.note(width, name + "-note-" + std::to_string(int(width)), width == 392 ? 2.f : 1.f);
            require(ui.tutorial_step == static_cast<int>(i + 1) && !view.widget("tutorial.coach.title").text.empty(),
                    "guide advances one page at a time");
            const auto& dismiss = view.widget("tutorial.close");
            const auto& next = view.widget("tutorial.next");
            require(dismiss.control == CompactControl::button && dismiss.name == T("guide.exit") &&
                    next.control == CompactControl::button && next.button == ButtonStyle::link &&
                    next.rect.right <= width - 14 && next.rect.top >= dismiss.rect.bottom, "note actions stay inside the note");
            if (i > 0 && i + 1 < kGuideSteps.size()) {
                const auto& back = view.widget("tutorial.back");
                const auto& where = view.widget("tutorial.focus");
                const auto before = [](const Widget& a, const Widget& b) {
                    return a.rect.bottom <= b.rect.top || a.rect.right + 7 <= b.rect.left;
                };
                require(before(back, where) && before(where, next), "guide actions fit in reading order without overlap");
            }
        }
        if (i + 1 < kGuideSteps.size()) view.click("tutorial.next");
    }
}

void emit_support_gallery(View& view, Services& services) {
    require(view.context.app.offline_smoke() && !view.output.empty(), "support gallery is isolated");
    const int probes = services.probes, system = services.system_probes;
    const int saves = services.save_attempts, erases = services.erase_attempts, launches = services.launch_attempts;
    support_help_gallery(view);
    support_about_gallery(view);
    support_data_gallery(view);
    support_updates_gallery(view);
    support_guide_gallery(view);
    require(services.probes == probes && services.system_probes == system && services.save_attempts == saves &&
            services.erase_attempts == erases && services.launch_attempts == launches &&
            !services.evidence().fake_auth_submissions && !services.evidence().fake_wifi_calls &&
            !services.evidence().network_calls && view.opened.empty(), "gallery never uses external actions");
}
