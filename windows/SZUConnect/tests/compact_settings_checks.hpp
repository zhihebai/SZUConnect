#pragma once

#include <cmath>
#include <cstdio>
#include <memory>
#include <optional>
#include <string>
#include <utility>

void compact_unreadable_account_checks(View& view, Services& services) {
    auto& app = view.context.app;
    auto& ui = view.ui;
    const auto settings = services.files.at(L"settings.json");
    const auto protected_form = [&] {
        require(view.widget("account.password").secret && !view.host.scene.find("notice.close") &&
            view.widget("account.feedback").text == T("settings.account.readFailed") &&
            !view.widget("account.save").enabled, "unreadable account shows recovery guidance and blocks overwrites");
        if (const auto save = view.widget("account.save").action) save();
        require(!services.save_attempts && !services.erase_attempts && services.files.at(L"settings.json") == settings &&
            app.settings().mode == MonitoringMode::recover, "a delayed callback cannot alter the vault or original mode");
    };
    stage = "unreadable account on home";
    view.layout(300, 430);
    require(app.credential_read_failed() && !app.should_offer_account() && !ui.auto_login_prompt &&
        !view.widget("home.autoLogin").checked, "a vault error is not a fresh install");
    view.click("home.autoLogin");
    app.set_draft("fixture-other", "fixture-draft-only");
    view.render("home-unreadable-account", 300, 0);
    require(ui.auto_login_prompt && !view.widget("account.enable").enabled, "cannot save and enable after a read failure");
    if (const auto enable = view.widget("account.enable").action) enable();
    protected_form();
    view.click("account.later");
    stage = "unreadable account in settings";
    ui.page = Page::settings;
    ui.tool = "settings";
    ui.anchored = false;
    app.set_draft("fixture-other", "fixture-draft-only");
    view.render("settings-unreadable-account", 460, 430);
    require(!view.widget("settings.automatic").enabled, "settings cannot enable automatic login with unreadable credentials");
    protected_form();
    view.click("account.discard");
    view.layout(460, 430);
    require(view.widget("account.feedback").text == T("settings.account.readFailed") && !app.snapshot().unsaved_changes &&
        !services.save_attempts && !services.erase_attempts, "discarding a draft does not dismiss the vault warning");
}

void compact_first_save_failure_checks(View& view) {
    stage = "settings first account save failure";
    auto services = std::make_unique<Services>(Scenario::setupSave);
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    View settings(app, view.context.hwnd, view.imaging, view.output);
    settings.ui.tool = "settings";
    settings.ui.page = Page::settings;
    settings.ui.anchored = false;
    require(app.offline_smoke() && !app.snapshot().has_saved, "isolated first account");
    app.set_draft("fixture-new", "fixture-only");
    settings.layout(460, 620);
    settings.click("account.show");
    settings.layout(460, 620);
    require(settings.ui.show_password, "explicit reveal before the failed save");
    settings.click("account.save");
    settings.render("settings-first-save-failed", 460, 620);
    const auto& feedback = settings.widget("account.feedback");
    require(feedback.live && feedback.role == Role::status && feedback.color == "danger" &&
            std::abs(feedback.rect.top - settings.widget("account.password").rect.bottom - 8.f) < .5f &&
            std::abs(feedback.rect.bottom + 8.f - settings.widget("account.save").rect.top) < .5f,
            "save errors sit between the field and the retry action in the account grid");
    require(settings.ui.account_feedback == "account.saveFailed" &&
            settings.widget("account.feedback").text == T("compact.home.saveFailed") &&
            settings.widget("account.password").secret && settings.widget("account.save").enabled &&
            !app.snapshot().has_saved && app.snapshot().unsaved_changes &&
            app.draft().account == "fixture-new" && app.draft().password == "fixture-only" &&
            fake->save_attempts == 1 && !fake->evidence().fake_auth_submissions,
            "first save failure offers a masked retry without claiming a prior account");
    app.shutdown();
}

void compact_review_checks(View& view) {
    stage = "account and area review after restart";
    for (const bool enable : {false, true}) {
        auto services = std::make_unique<Services>(Scenario::preferences);
        auto* fake = services.get();
        fake->files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"manual","area":"teaching","reviewAccountArea":true})";
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        View owner(app, view.context.hwnd, view.imaging, view.output);
        View settings(app, view.context.hwnd, view.imaging, view.output);
        settings.ui.tool = "settings";
        settings.ui.page = Page::settings;
        settings.ui.anchored = false;
        settings.context.panel = &owner.ui;
        settings.context.copied = [&settings](const std::string& id) { settings.ui.copied = id; };
        if (enable) settings.layout(460, 480);
        else settings.render("review-login-460", 460, 480);
        require(app.offline_smoke() && app.account_area_review_required() && !app.snapshot().unsaved_changes &&
                settings.widget("account.feedback").text == T("compact.home.reviewArea") &&
                !settings.host.scene.find("notice.close") &&
                settings.widget("account.save").enabled && settings.widget("account.password").secret &&
                !settings.host.scene.find("account.loginOnce") && !settings.widget("settings.automatic").checked,
                "review before submitting, with a save action even when credentials are unchanged");
        if (enable) {
            settings.click("settings.automatic");
            require(settings.opened == "reviewAutomaticArea" && app.account_area_review_required() &&
                    app.snapshot().mode == MonitoringMode::manual, "a toggle alone cannot accept an interrupted save");
            compact_review_pending_area(owner.context, true);
            owner.render("review-automatic-300", 300, 0);
            require(owner.ui.home_enable_after_save && owner.ui.home_form_area == CampusArea::teaching &&
                    owner.widget("account.password").secret && owner.widget("account.enable").enabled &&
                    owner.widget("account.formTitle").text == T("compact.panel.check") &&
                    !owner.host.scene.find("notice.close") &&
                    std::count_if(owner.host.scene.widgets.begin(), owner.host.scene.widgets.end(), [](const Widget& w) {
                        return w.text == T("compact.home.reviewArea");
                    }) == 1,
                    "the panel shows the pending saved area and masks the password before confirmation");
            owner.click("account.enable");
        } else {
            settings.click("account.save");
            settings.layout(460, 480);
            require(settings.ui.copied.empty() && settings.widget("account.feedback").text != T("account.savedDone"),
                    "reviewing an unchanged account does not announce a credential write");
        }
        require(!app.account_area_review_required() && !fake->save_attempts && !fake->evidence().fake_auth_submissions &&
                app.snapshot().mode == (enable ? MonitoringMode::recover : MonitoringMode::manual) &&
                app.snapshot().area == CampusArea::teaching, "review respects the explicit mode without rewriting credentials");
        if (enable) {
            app.set_draft("fixture-other", "fixture-new");
            const auto current = app.snapshot();
            const auto stale_draft = app.draft_revision();
            app.set_draft("fixture-corrected", "fixture-updated");
            settings.opened.clear();
            const auto before = fake->files.at(L"settings.json");
            compact_select_login_area(settings.context, CampusArea::dormitory, current, stale_draft);
            require(!owner.ui.home_area_pending(app.snapshot()) && settings.opened.empty(),
                    "an old area menu cannot change a later draft");
            compact_select_login_area(settings.context, CampusArea::dormitory, current, app.draft_revision());
            require(owner.ui.home_area_pending(app.snapshot()) && owner.ui.home_form_area == CampusArea::dormitory &&
                    settings.opened == "reviewPanelArea" && app.snapshot().area == CampusArea::teaching &&
                    before == fake->files.at(L"settings.json") && !fake->save_attempts && !fake->evidence().fake_auth_submissions,
                    "a new area cannot become active with the old credentials while editing in settings");
            compact_review_pending_area(owner.context, false);
            owner.layout(300, 540);
            require(owner.widget("account.save").enabled && owner.widget("account.password").secret &&
                    !owner.host.scene.find("account.loginOnce"), "review the pair together before saving");
        }
        app.shutdown();
    }
}

void compact_network_editor_checks(View& view) {
    stage = "settings concurrent network editors";
    struct TestWindow {
        HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
        ~TestWindow() { if (hwnd) DestroyWindow(hwnd); }
    } window;
    require(window.hwnd != nullptr, "isolated controller timers");
    for (bool wifi : {false, true}) {
        auto fake = std::make_unique<Services>(Scenario::preferences);
        const std::string current = fake->id, editing = "87654321";
        NetworkMemory memory("00112233445566778899aabbccddeeff");
        const auto now = AppController::wall_now();
        memory.remember(fake->wifi().descriptor, "teaching", true, false, now, current);
        auto other = fake->wifi().descriptor;
        other.raw = {{"gw", "02:00:00:00:00:77"}, {"gwip", "192.0.2.129"}, {"net", "192.0.2.128/25"}};
        memory.remember(other, "teaching", true, false, now, editing);
        fake->files[L"network-memory.json"] = memory.encode();
        NetworkLabels labels;
        labels.update_automatic(current, fake->label());
        labels.update_automatic(editing, {"Room", "wifi", std::nullopt, false});
        fake->files[L"network-labels.json"] = labels.encode();
        AppController model(window.hwnd, RuntimeMode::normal, std::move(fake));
        model.start();
        require(model.offline_smoke() && model.remembered_networks().size() == 2 && model.can_edit_wifi_name(editing),
            "two unrelated isolated memories and a manually editable Wi-Fi name");
        View editor(model, view.context.hwnd, view.imaging, view.output);
        View details(model, view.context.hwnd, view.imaging, view.output);
        auto& ui = editor.ui;
        ui.page = Page::settings;
        ui.tool = "settings";
        ui.anchored = false;
        const auto initial = [&] { return wifi ? model.wifi_name(editing) : model.network_name(editing); };
        const auto open = [&](const std::wstring& draft) {
            ui.begin_network_edit(editing, wifi, win::widen(initial()));
            ui.begin_confirmation();
            ui.overlays.emplace_back(wifi ? "wifiName" : "memoryRename");
            ui.network_name_draft = draft;
            editor.layout(460, 430);
            require(ui.network_edit_pending() && editor.widget("memory.nameSave").enabled,
                "network editor accepts a fresh draft");
        };
        open(L"Room-draft");
        details.ui.network_name_id = current;
        details.ui.network_forget_epoch = model.snapshot().epoch;
        details.ui.begin_confirmation();
        details.ui.overlays.emplace_back("memoryForget");
        details.layout(460, 430);
        details.click("memory.forgetConfirm");
        editor.layout(460, 430);
        require(details.ui.overlays.empty() && model.remembered_networks().size() == 1 &&
            model.remembered_networks().front().id == editing && ui.network_edit_pending() &&
            ui.network_name_draft == L"Room-draft", "another window forgets only its own target");
        require(editor.widget("memory.nameSave").enabled, "forgetting an unrelated network keeps the other draft savable");
        editor.click("memory.nameSave");
        require(ui.overlays.empty() && initial() == "Room-draft", "the original record receives its draft");
        ui.clear_network_edit();
        open(L"Late-draft");
        const auto late = editor.widget("memory.nameSave").action;
        require(ui.network_confirmation_epoch && ui.network_confirmation_targets &&
            ui.network_confirmation_targets->size() == 1, "target captured");
        ++*ui.network_confirmation_epoch;
        late();
        editor.layout(460, 430);
        require(!editor.widget("memory.nameSave").enabled && initial() == "Room-draft",
            "an unrelated list update does not lift the physical epoch check");
        ui.network_confirmation_epoch = model.snapshot().epoch;
        ui.network_confirmation_targets->front().second -= 1;
        late();
        editor.layout(460, 430);
        require(!editor.widget("memory.nameSave").enabled && initial() == "Room-draft",
            "a record recreated under the same id rejects the old draft");
        ui.network_confirmation_targets->front().second = model.remembered_networks().front().created;
        require(wifi ? model.set_wifi_name(editing, "Newer") : model.rename_network(editing, "Newer"),
            "concurrent write to the edited field");
        late();
        editor.layout(460, 430);
        require(!editor.widget("memory.nameSave").enabled && initial() == "Newer",
            "a delayed write cannot replace a newer value");
        model.forget_network(editing);
        late();
        editor.layout(460, 430);
        require(!editor.widget("memory.nameSave").enabled && model.remembered_networks().empty(),
            "a delayed write cannot restore a removed record");
        model.shutdown();
    }
}

void compact_recovery_checks(View& view) {
    stage = "recovery journal options";
    for (const bool future : {false, true}) {
        auto services = std::make_unique<Services>(Scenario::preferences);
        auto* fake = services.get();
        const std::string original = future ? R"({"schema":2,"generation":1,"holds":[]})" : "{broken";
        fake->files[L"recovery.json"] = original;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        View pane(app, view.context.hwnd, view.imaging, view.output);
        pane.layout(300, 430);
        require(app.offline_smoke() && app.snapshot().recovery_unreadable &&
                app.snapshot().recovery_repairable == !future &&
                pane.widget("home.action.guard").text == T(future ? "compact.recovery.settings" : "compact.state.repair") &&
                !pane.host.scene.find("notice.close"), "one journal warning and a path to login settings");
        pane.click("home.action.guard");
        require(pane.opened == "guard", "the recovery action only opens settings");
        app.clear_notice();
        pane.ui.tool = "settings";
        pane.ui.page = Page::settings;
        pane.ui.anchored = false;
        pane.ui.home_focus = "home.guard";
        pane.render(future ? "settings-journal-new" : "settings-journal-damaged", 460, 430);
        require(pane.widget("settings.recovery.detail").text == T("compact.state.journal") &&
                pane.widget("settings.recovery.paused").role == Role::status &&
                !pane.host.scene.find("guard.banner") && !pane.host.scene.find("guard.releaseTLS") &&
                !pane.host.scene.find("guard.pause"), "persistent settings guidance without unrelated release actions");
        if (future) {
            require(!app.can_repair_recovery() && !pane.host.scene.find("settings.recovery.repair") &&
                pane.widget("settings.recovery.unavailable").role == Role::status,
                "a journal from a newer release cannot be reset");
        } else {
            require(app.can_repair_recovery() && !pane.host.scene.find("settings.recovery.unavailable") &&
                pane.widget("settings.recovery.repair").name == T("compact.recovery.repair"),
                "repair is offered only for confirmed damage");
            pane.click("settings.recovery.repair");
        }
        require(app.snapshot().recovery_unreadable && fake->files.at(L"recovery.json") == original &&
                !fake->evidence().fake_auth_submissions && !fake->evidence().production_storage_accesses,
                "offline UI invocation cannot silently confirm a repair or submit credentials");
        app.shutdown();
    }
}

void compact_allowed_network_checks(View& view) {
    stage = "settings mixed remembered networks";
    HomeTimerWindow window;
    auto services = std::make_unique<Services>(Scenario::preferences);
    auto* fake = services.get();
    const auto current = fake->id;
    const std::string second = "10000002", room = "10000003", wired = "10000004";
    NetworkMemory memory("00112233445566778899aabbccddeeff");
    const auto now = AppController::wall_now();
    memory.remember(fake->wifi().descriptor, "teaching", true, false, now, current);
    memory.remember({"wifi", {{"gw", "02:00:00:00:00:72"}}}, "teaching", true, false, now - 60, second);
    memory.remember({"wifi", {{"gw", "02:00:00:00:00:73"}}}, "dormitory", true, true, now - 120, room);
    memory.remember({"ethernet", {{"gw", "02:00:00:00:00:74"}}}, "teaching", true, false, now - 180, wired);
    NetworkLabels labels;
    labels.update_automatic(current, fake->label());
    labels.update_automatic(second, fake->label());
    labels.update_automatic(room, {"Room-WLAN", "wifi", "Room-WLAN", false});
    labels.rename(room, "宿舍路由器");
    labels.update_automatic(wired, {"实验室网线", "ethernet", std::nullopt, false});
    wifi::Preferences prefs;
    prefs.auto_join = true;
    prefs.excluded.insert(second);
    fake->files[L"network-memory.json"] = memory.encode();
    fake->files[L"network-labels.json"] = labels.encode();
    fake->files[L"wifi-recovery.json"] = prefs.encode().value();
    AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    require(app.offline_smoke() && app.remembered_networks().size() == 4 && app.wifi_candidates().size() == 3,
        "two matching names, one alias and one wired record");
    View pane(app, view.context.hwnd, view.imaging, view.output);
    pane.ui.page = Page::settings;
    pane.ui.tool = "settings";
    pane.ui.anchored = false;
    const auto& scene = pane.host.scene;
    constexpr UINT rename = 1, forget = 3, find = 5;                         // 每行 ⋯ 菜单里的三件事
    const auto pick = [&](const std::string& id, UINT command) {
        set_settings_menu_selection(command);
        pane.click("memory.manage." + id);
        pane.layout(460, 530);
    };
    const auto contains = [&](const std::string& key, const std::wstring& part) {
        return pane.widget(key).text.find(part) != std::wstring::npos;
    };
    const auto rows = [&] {
        int hints = 0;
        for (const auto& w : scene.widgets) hints += w.text == T("settings.form.twins");
        require(hints == 1, "one explanation for networks that share a name");
        for (const auto& id : {current, second, room, wired}) {
            const auto& more = pane.widget("memory.manage." + id);
            require(more.role == Role::button && more.enabled && more.name.find(win::widen(app.network_name(id))) != std::wstring::npos,
                    "every network has its own menu, named after it");
            const bool wireless = id != wired;
            require(contains("memory.detail." + id, T("fluent.network.found")) == (wireless && app.wifi_preferences().auto_join && app.wifi_selected(id)),
                    "the row says whether Wi-Fi recovery will look for it");
            require(contains("memory.detail." + id, T("memory.currentConnection")) == (id == current), "only one row is the current connection");
        }
        require(contains("memory.detail." + room, L"Room-WLAN"), "an alias still shows its real Wi-Fi name");
    };
    pane.render("settings-allowed-460", 460, 0);
    rows();
    require(pane.widget("wifi.autoJoin").checked && app.wifi_selected(current) && !app.wifi_selected(second) &&
            app.wifi_selected(room), "same-name Wi-Fi selections stay independent");
    pick(second, rename);
    require(pane.opened == "memoryRename" && pane.ui.network_name_id == second &&
            pane.ui.network_name_draft == win::widen(app.network_name(second)), "a rename targets the row its menu belongs to");
    pane.opened.clear();
    const auto old_menu = pane.widget("memory.manage." + second).action;
    const auto old_clear = pane.widget("memory.forgetAll").action;
    pane.click("settings.tab.1");
    pane.layout(460, 430);
    set_settings_menu_selection(find);
    old_menu();
    set_settings_menu_selection(0);
    old_clear();
    require(!app.wifi_selected(second) && pane.opened.empty(), "an inactive page cannot change the saved Wi-Fi range or ask to remove everything");
    pane.click("settings.tab.0");
    pane.render("settings-allowed-large-460", 460, 430, true, 192, 1.5f, false, "settings.memory");
    rows();
    pane.render("settings-allowed-max-460", 460, 430, false, 192, 2, false, "memory.manage." + room);
    rows();
    pick(second, find);
    require(app.wifi_selected(second) && app.wifi_selected(current), "adding one network leaves its namesake alone");
    pick(current, find);
    rows();
    require(!app.wifi_selected(current) && app.wifi_selected(second) && app.wifi_selected(room) &&
            app.remembered_networks().size() == 4 && !fake->evidence().fake_auth_submissions &&
            !fake->evidence().fake_wifi_calls, "selection is local and cannot remove or join a network");
    pane.render("settings-allowed-selected-460", 460, 0);
    pick(second, forget);
    require(pane.opened == "memoryForget" && pane.ui.network_name_id == second && !app.wifi_selected(current) && app.wifi_selected(second),
        "removal must ask about this very record even when its name is shared");
    pane.ui.begin_confirmation();
    pane.ui.overlays.emplace_back("memoryForget");
    pane.render("settings-allowed-confirm-460", 460, 430);
    require(pane.widget("memory.forgetConfirm").enabled &&
            pane.widget("sheet.title").text.find(win::widen(app.network_display_name(second))) != std::wstring::npos &&
            pane.widget("memory.forgetTarget").text.find(T("memory.entry.teaching")) != std::wstring::npos &&
            pane.widget("memory.forgetTarget").text.find(T("memory.currentConnection")) == std::wstring::npos,
        "a same-name removal identifies the selected network before confirmation");
    pane.click("memory.forgetCancel");
    require(pane.ui.overlays.empty() && app.remembered_networks().size() == 4 && app.wifi_selected(second),
        "cancelling removal keeps the record and its Wi-Fi preference");
    if (!pane.output.empty()) {
        pane.layout(460, 430);
        pane.click("wifi.autoJoin");
        for (const auto& id : {current, second, room}) app.forget_network(id);
        pane.layout(460, 430);
        pane.render("gallery-settings-wired-only-460", 460, 0);
        require(app.remembered_networks().size() == 1 && app.wifi_candidates().empty() &&
                !pane.widget("wifi.autoJoin").enabled && !contains("memory.detail." + wired, T("fluent.network.found")),
            "wired-only memory cannot be used for Wi-Fi recovery");
        app.forget_all_networks();
        pane.render("gallery-settings-no-networks-460", 460, 0);
        require(app.remembered_networks().empty() && !pane.widget("wifi.autoJoin").enabled &&
                !scene.find("memory.manage." + wired) && !scene.find("memory.forgetAll") && !fake->evidence().fake_wifi_calls,
            "empty network memory disables finding and removal");
    }
    app.shutdown();
}

void compact_settings_reference_checks(View& owner) {
    stage = "settings reference surfaces";
    HomeTimerWindow window;
    auto services = std::make_unique<Services>(Scenario::preferences);
    auto* fake = services.get();
    const auto wifi_id = fake->id;
    const std::string wired = "10000104";
    NetworkMemory memory("00112233445566778899aabbccddeeff");
    const auto now = AppController::wall_now();
    memory.remember(fake->wifi().descriptor, "teaching", true, false, now, wifi_id);
    memory.remember({"ethernet", {{"gw", "02:00:00:00:00:74"}}}, "dormitory", true, true, now - 60, wired);
    NetworkLabels labels;
    labels.update_automatic(wifi_id, fake->label());
    labels.update_automatic(wired, {"宿舍有线网络", "ethernet", std::nullopt, false});
    fake->files[L"network-memory.json"] = memory.encode();
    fake->files[L"network-labels.json"] = labels.encode();
    fake->launched = true;
    AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    require(app.offline_smoke() && app.remembered_networks().size() == 2 && app.wifi_candidates().size() == 1 &&
            app.snapshot().has_saved && app.snapshot().mode == MonitoringMode::recover, "isolated reference fixture");
    View frame(app, owner.context.hwnd, owner.imaging, owner.output);
    frame.ui.page = Page::settings;
    frame.ui.tool = "settings";
    frame.ui.anchored = false;
    frame.ui.notifications_enabled = true;
    constexpr float width = 460, right = width - design::size::pad - design::size::row_right;
    const auto check_tabs = [&](int current) {
        const auto& selected = frame.widget("settings.tab." + std::to_string(current));
        int members = 0, indicators = 0;
        for (const auto& item : frame.host.scene.widgets) {
            if (item.layer != selected.layer) continue;
            if (item.group == selected.group) {
                ++members;
                require(item.role == Role::tab && item.focusable && item.step,
                        "the keyboard cycle only includes interactive tabs");
            }
            if (item.control != CompactControl::pill) continue;
            ++indicators;
            require(!item.scrolls && !item.focusable &&
                    std::abs(item.rect.left + item.rect.right - selected.rect.left - selected.rect.right) < 1.f &&
                    std::abs(item.rect.bottom - selected.rect.bottom + 1) < .5f &&
                    std::abs(item.rect.right - item.rect.left - 20) < .5f &&
                    std::abs(item.rect.bottom - item.rect.top - 3) < .5f,
                    "the single tab indicator is centered under the active tab");
        }
        require(selected.checked && selected.group == "settings.tab" && members == 3 && indicators == 1,
                "both ends of the tab group wrap without a phantom fourth target");
    };
    const auto check_row_icon = [&](const std::string& id) {
        const auto& rect = frame.widget(id).rect;
        require(std::abs(rect.right - right - 4) < .5f && rect.right - rect.left >= 32 && rect.bottom - rect.top >= 32,
                "trailing row action keeps its full square target and shared alignment " + id);
    };
    const auto check_control = [&](const std::string& id, float expected) {
        const auto& widget = frame.widget(id);
        const auto& r = widget.rect;
        const auto measured = std::ceil(frame.canvas.measure(widget.text, widget.style, 10000).width);
        const float padding = widget.control == CompactControl::combo ? design::size::combo_padding :
            2.f * design::size::button_pad + (widget.icon == "external-link" ? 18.f : 0.f);
        require(std::abs(r.right - right) < .5f && std::abs(r.bottom - r.top - 32) < .5f &&
                std::abs(r.right - r.left - std::max(expected, measured + padding)) < .5f,
                "settings row matches the reference control width with room for the system font " + id);
    };
    const auto show = [&](const std::string& name, float expected, int dividers) {
        frame.render("final-settings-" + name, width, 0);
        check_tabs(frame.ui.settings_tab);
        const auto& layer = frame.host.scene.layers.front();
        const auto h = layer.content_height + layer.viewport.top;
        require(std::abs(h - expected) <= 8 && h <= CompactWindow::utility_limit, "settings height " + name + " = " + std::to_string(h));
        for (int i = 0; i < 3; ++i) {
            const auto& tab = frame.widget("settings.tab." + std::to_string(i));
            require(std::abs(tab.rect.top - 36.f) <= 1.f && std::abs(tab.rect.bottom - 76.f) <= 1.f && tab.checked == (frame.ui.settings_tab == i) &&
                    (i || std::abs(tab.rect.left + 12.f - design::size::pad) <= 2.f), "tabs start on the same edge as the cards " + name);
        }
        // 左右留白对称，每张卡片都是 420 宽
        int cards = 0, lines = 0;
        const Widget* card = nullptr;
        for (const auto& w : frame.host.scene.widgets) {
            if (w.control == CompactControl::hairline && card && w.layer == card->layer && w.scrolls) {
                ++lines;
                require(w.rect.top > card->rect.top && w.rect.bottom < card->rect.bottom &&
                        std::abs(w.rect.left - card->rect.left) < .5f && std::abs(w.rect.right - card->rect.right) < .5f &&
                        std::abs(w.rect.bottom - w.rect.top - 1) < .5f, "full-width divider inside its card " + name);
            }
            if (w.control != CompactControl::card) continue;
            if (!card) require(std::abs(w.rect.top - frame.widget("settings.tab.0").rect.bottom - 12) < .6f,
                               "first card follows the tab strip by twelve DIP " + name);
            require(!card || w.rect.top >= card->rect.bottom + design::size::group_gap, "card group spacing " + name);
            card = &w;
            ++cards;
            require(std::abs(w.rect.left - design::size::pad) < .6f && std::abs(w.rect.right - (width - design::size::pad)) < .6f, "card margins " + name);
        }
        require(cards == 3 && lines == dividers, "card count and row separators " + name + " = " +
                std::to_string(cards) + "/" + std::to_string(lines));
    };
    // 一行：标题从图标列后面开始，控件贴右边，两者上下居中对齐
    const auto row = [&](const std::string& label_id, const std::string& control_id, float right_edge) {
        const auto& label = frame.widget(label_id);
        const auto& control = frame.widget(control_id);
        const float middle = (control.rect.top + control.rect.bottom) / 2;
        require(label.text.find(L'：') == std::wstring::npos && label.rect.left >= design::size::pad + design::size::row_left - 1 &&
                std::abs(control.rect.right - right_edge) < 1.f && label.rect.right <= control.rect.left + .5f &&
                label.rect.top < middle && middle < label.rect.bottom + 22, "settings label and control " + label_id);
    };
    const auto click = [&](const std::string& key) {
        frame.click(key);
        frame.layout(width, 640);
    };
    const auto choose = [&](const std::string& key, UINT command) {
        set_settings_menu_selection(command);
        click(key);
    };
    show("51-login", 580, 4);
    check_control("account.change", 64);
    check_control("guard.area", 104);
    check_row_icon("memory.manage." + wifi_id);
    row("settings.area", "guard.area", right);
    row("settings.automatic.row", "settings.automatic", right);
    row("wifi.autoJoin.row", "wifi.autoJoin", right);
    require(!frame.widget("wifi.autoJoin").checked && !frame.host.scene.find("wifi.powerOn") &&
            !frame.host.scene.find("account.password"), "an unchanged account has no native password field, and the Wi-Fi switch only shows with finding on");
    const auto& heading = frame.widget("settings.memory");
    const auto& remove = frame.widget("memory.forgetAll");
    require(remove.center && std::abs(remove.rect.right - (width - design::size::pad - 1)) < .5f &&
            std::abs(remove.rect.right - remove.rect.left - std::ceil(frame.canvas.measure(remove.text, remove.style, 10000).width) - 8) < .5f &&
            remove.rect.left >= heading.rect.right && remove.rect.bottom - remove.rect.top >= 28,
            "remove-all shares the section edge and retains a full click target");
    click("wifi.autoJoin");
    require(!frame.widget("wifi.powerOn").checked, "finding never grants permission to turn on Wi-Fi");
    click("account.change");
    show("52-edit", 730, 4);
    const auto save = frame.widget("account.save").rect;
    const auto cancel = frame.widget("account.discard").rect;
    const auto password = frame.widget("account.password").rect;
    require(std::abs(password.top - frame.widget("account.account").rect.bottom - 8) < .5f &&
            std::abs(save.top - password.bottom - 8) < .5f, "account form uses equal vertical field and action gaps");
    require(save.right - save.left >= 80 && cancel.right - cancel.left >= 80 &&
            std::abs(cancel.left - save.right - 8) < .5f && save.top == cancel.top &&
            std::abs(frame.widget("account.account").rect.left - save.left) < .5f,
            "account actions align to the fields and keep the reference widths and gap");
    require(frame.widget("account.password").secret && !frame.widget("account.save").enabled &&
            frame.widget("memory.detail." + wifi_id).text.find(T("fluent.network.found")) != std::wstring::npos &&
            std::abs(frame.widget("account.account").rect.right - right) < 1.f &&
            std::abs(frame.widget("account.account").rect.left - frame.widget("account.password").rect.left) < 1.f,
            "the selected network indicates recovery independently of account editing");
    const auto check_eye = [&] {
        const auto& eye = frame.widget("account.show");
        const auto& secret = frame.widget("account.password");
        require(std::abs((eye.rect.top + eye.rect.bottom) - (secret.rect.top + secret.rect.bottom)) < 1.f &&
                eye.rect.left >= secret.rect.right - .5f && eye.rect.right <= right,
                "the reveal button is centred at the end of the password field");
        require(eye.rect.bottom - eye.rect.top >= 28 && eye.rect.right - eye.rect.left >= 28,
                "the reveal button retains a full 28 DIP target");
        require(std::abs(eye.rect.left - secret.rect.right - 4) < .5f && std::abs(right - eye.rect.right - 2) < .5f &&
                std::abs((eye.rect.right - eye.rect.left) - (eye.rect.bottom - eye.rect.top)) < .5f,
                "password reveal keeps its square hover area inside the field");
        require(secret.secret && secret.text.empty(), "the password editor does not expose text to the scene");
    };
    check_eye();
    frame.render("final-settings-edit-large", width, 430, false, 192, 2, false, "account.password");
    check_tabs(0);
    check_eye();
    const auto& power = frame.widget("wifi.powerOn");
    require(power.control == CompactControl::checkbox && std::abs(power.rect.left - frame.widget("wifi.autoJoin.row").rect.left) < .5f &&
            power.rect.right - power.rect.left >= design::size::check + design::size::check_label_gap +
                frame.canvas.measure(power.text, power.style, 10000).width,
            "Wi-Fi power aligns with its parent label and retains its full click area");
    for (const auto* id : {"settings.automatic", "wifi.autoJoin"}) {
        const auto& toggle = frame.widget(id);
        require(toggle.rect.bottom - toggle.rect.top >= frame.canvas.line_height(TextStyle::body) + 7.5f &&
                toggle.rect.right - toggle.rect.left >= design::size::toggle_w + 10.f +
                    frame.canvas.measure(toggle.text, TextStyle::body, 10000).width,
                "large switch state text stays inside its hit target " + std::string(id));
    }
    frame.render("final-settings-edit-short-end", width, 640, false, 192, 1, false, "settings.guard.disclosure");
    const auto& short_page = frame.host.scene.layers.front();
    require(short_page.scroll > 0 && short_page.viewport.bottom >=
            frame.host.scene.visible_rect(frame.widget("settings.guard.disclosure")).bottom,
            "the last login control remains reachable in a short work area");
    click("account.discard");
    choose("memory.manage." + wifi_id, 5);
    show("56-no-selection", 614, 4);
    require(!app.wifi_selected(wifi_id) && frame.widget("wifi.selection.detail").text == T("settings.form.required"),
            "recovery guidance when nothing is selected");
    click("settings.tab.1");
    choose("probe.mode", 2);
    show("57-empty", 436, 1);
    require(std::abs(frame.widget("home.websites.summary").rect.left - design::size::pad - 1) < .5f,
            "the empty list note aligns with its section heading");
    const auto presets = frame.widget("internet.presets").rect;
    const auto input = frame.widget("internet.url").rect;
    require(std::abs(presets.right - right) < .5f && std::abs(presets.left - frame.widget("probe.mode").rect.left) < .5f &&
            presets.right - presets.left >= 104 && std::abs(presets.left - input.right - 8) < .5f &&
            presets.top == input.top && presets.bottom == input.bottom, "preset and detection selectors share the same column");
    row("settings.probe", "probe.mode", right);
    row("settings.background.row", "settings.background", right);
    require(!frame.host.scene.find("internet.strategy") && !frame.host.scene.find("internet.add") &&
            !frame.host.scene.find("internet.remove.website-1"), "no inactive route controls on an empty list");
    frame.ui.internet_url = L"https://www.szu.example/";
    frame.layout(width, 640);
    const auto before_site = frame.host.scene.layers.front().scroll;
    click("internet.add");
    require(frame.host.scene.layers.front().scroll == before_site,
            "adding a website leaves the page still when the editor already fits");
    show("53-detection", 518, 3);
    check_control("probe.mode", 104);
    check_control("internet.presets", 104);
    check_control("internet.strategy", 159);
    check_row_icon("internet.remove.website-1");
    const auto check_site_row = [&](const std::string& id) {
        const auto box = frame.widget("internet.enabled." + id).rect;
        const auto site = frame.widget("internet.name." + id).rect;
        const auto erase = frame.widget("internet.remove." + id).rect;
        require(std::abs(box.left - design::size::pad - design::size::row_left) < .5f &&
                std::abs(box.bottom - box.top - design::size::check_row) < .5f &&
                std::abs(site.left - box.right - 12) < .5f && std::abs(erase.left - site.right - 12) < .5f &&
                std::abs(box.top + box.bottom - site.top - site.bottom) < 1 &&
                std::abs(erase.top + erase.bottom - site.top - site.bottom) < 1,
                "website row keeps the checkbox and remove action centred around its wrapping label");
    };
    check_site_row("website-1");
    row("internet.strategy.heading", "internet.strategy", right);
    require(frame.widget("internet.enabled.website-1").checked && frame.widget("probe.mode").control == CompactControl::combo &&
            frame.widget("internet.strategy").control == CompactControl::combo, "one enabled website has one path selector");
    frame.ui.internet_url = L"https://a-long-website-name.with-several-labels.for-large-text.szu.example/";
    frame.layout(width, 640);
    click("internet.add");
    frame.render("final-settings-site-large", width, 640, false, 192, 2, false, "internet.enabled.website-2");
    check_site_row("website-1");
    check_site_row("website-2");
    const auto wrapped = frame.widget("internet.name.website-2").rect;
    require(wrapped.bottom - wrapped.top > design::size::row * 2, "the large website sample exercises multi-line layout");
    click("internet.remove.website-2");
    click("settings.tab.2");
    show("54-general", 774, 9);
    check_control("appearance", 104);
    check_control("settings.taskbar", 82);
    check_control("settings.updates.check", 78);
    for (const auto* id : {"settings.export", "settings.deleteAccount", "settings.uninstall"})
        check_control(id, 64);
    const auto& report = frame.widget("settings.export");
    require(report.rect.bottom <= frame.host.scene.viewport(report).bottom, "report action fits the initial viewport");
    frame.render("final-settings-general-end", width, CompactWindow::utility_height, false, 192, 1, false, "settings.uninstall");
    row("settings.appearance", "appearance", right);
    row("settings.launch.label", "settings.launch", right);
    row("settings.taskbar.label", "settings.taskbar", right);
    row("settings.notifications.label", "settings.notifications", right);
    row("settings.updates.auto.row", "settings.updates.auto", right);
    row("settings.export.row", "settings.export", right);
    // Check each directed tab change with a constrained viewport, including a reversal.
    for (int next : {1, 2, 0, 1, 0, 2}) {
        frame.click("settings.tab." + std::to_string(next));
        frame.layout(width, 430);
        frame.geometry(width, 430);
        check_tabs(next);
        require(frame.ui.settings_tab == next && !frame.ui.show_password &&
                !frame.host.scene.find("account.password") &&
                (frame.host.scene.find("internet.url") != nullptr) == (next == 1),
                "a tab change retires previous editors without moving the tab strip");
        for (int i = 0; i < 3; ++i) {
            const auto& tab = frame.widget("settings.tab." + std::to_string(i));
            require(tab.checked == (i == next) && !tab.scrolls && std::abs(tab.rect.top - 36.f) <= 1.f,
                    "tabs stay fixed above the scrolling page");
        }
    }
    for (int delta : {1, -1}) {
        const int current = frame.ui.settings_tab;
        const auto step = frame.widget("settings.tab." + std::to_string(current)).step;
        step(delta);
        frame.layout(width, 430);
        check_tabs(delta == 1 ? 0 : 2);
    }
    require(!fake->evidence().fake_auth_submissions && !fake->evidence().fake_wifi_calls &&
            !fake->launch_attempts && !fake->save_attempts && !fake->erase_attempts && !fake->direct_sites && !fake->system_sites,
            "reference frames do not authenticate or change operating system preferences");
    app.shutdown();
}

void compact_settings_checks(View& view, Services& services) {
    compact_settings_reference_checks(view);
    compact_first_save_failure_checks(view);
    compact_recovery_checks(view);
    compact_review_checks(view);
    compact_network_editor_checks(view);
    compact_allowed_network_checks(view);
    auto& app = view.context.app;
    auto& ui = view.ui;
    ui.page = Page::settings;
    ui.tool = "settings";
    ui.anchored = false;
    auto& scene = view.host.scene;
    const auto layout = [&] { view.layout(460, 430); };
    const auto click = [&](const std::string& key) { view.click(key); layout(); };
    const auto tab = [&](int i) {
        const auto id = "settings.tab." + std::to_string(i);
        click(id);
        require(ui.settings_tab == i && view.widget(id).checked &&
            view.widget("settings.title").text == T("settings.title"), "settings keeps the window title across tabs");
    };
    const auto height = [&] {
        const auto& layer = scene.layers.front();
        return std::ceil(layer.viewport.top + layer.content_height);
    };
    stage = "settings daily";
    require(app.offline_smoke() && app.snapshot().has_saved && app.snapshot().mode == MonitoringMode::recover &&
        !app.should_offer_account(), "upgrade keeps the existing account and preference");
    view.render("settings-existing", 460, 0);
    const auto login_height = height();
    tab(1);
    const auto detection_height = height();
    tab(2);
    const auto general_height = height();
    std::printf("Settings 460 DIP: login %.0f, detection %.0f, general %.0f.\n",
        login_height, detection_height, general_height);
    require(login_height <= CompactWindow::utility_height && detection_height <= CompactWindow::utility_height &&
        general_height <= CompactWindow::utility_limit, "login and detection fit the viewport, general scrolls within it");

    stage = "settings network confirmations";
    tab(0);
    require(!scene.find("account.password") && !scene.find("account.account") &&
            view.widget("account.feedback").text.find(win::widen(app.snapshot().saved_account_hint)) != std::wstring::npos,
            "the stored account initially uses a masked summary without password controls");
    click("account.change");
    const auto reveal = view.widget("account.show").action;
    require(view.widget("account.password").secret && !view.widget("account.save").enabled,
            "editing a saved account masks the password and requires a change to save");
    click("account.discard");
    reveal();
    require(!scene.find("account.password") && !ui.show_password && !services.save_attempts,
            "cancelling even a clean form retires password reveal");
    click("settings.guard.disclosure");
    const auto& explanation = view.widget("status.campusVerification");
    require(scene.visible_rect(explanation).top >= scene.layers.front().viewport.top &&
            scene.visible_rect(explanation).bottom <= scene.layers.front().viewport.bottom,
            "opening the explanation exposes its first line on a short window");
    view.render("settings-guard-460", 460, 0);
    require(ui.settings_guard_expanded && !scene.find("guard.revoke") && !scene.find("guard.forget") &&
            scene.find("campus.verify"),
        "remembered connection exposes campus verification without an unrelated trust action");
    view.render("settings-guard-large-460", 460, 430, false, 192, 1.5f, false, "settings.guard.disclosure");
    click("settings.guard.disclosure");
    view.canvas.set_text_scale(2.f);
    layout();
    click("settings.guard.disclosure");
    {
        const auto& disclosure = view.widget("settings.guard.disclosure");
        const auto button = scene.visible_rect(disclosure);
        const auto body = scene.visible_rect(view.widget("status.campusVerification"));
        const auto viewport = scene.layers.front().viewport;
        require(button.top >= viewport.top && button.bottom <= body.top && body.bottom <= viewport.bottom &&
                scene.hit((button.left + button.right) / 2, (button.top + button.bottom) / 2) == &disclosure,
                "at 200% opening protection keeps the collapse target and explanation together below the tabs");
    }
    click("settings.guard.disclosure");
    require(!scene.find("memory.forgetAll"), "removing everything is only offered when there is more than one network");
    view.render("settings-login-460", 460, 430);
    require(!ui.settings_guard_expanded && !scene.find("campus.verify"), "collapsed guard hides its actions");
    {
        UiState draft;
        auto snap = app.snapshot();
        draft.begin_home_area(snap);
        require(!draft.pending_input(snap) && draft.home_area_current(snap), "prefilling an area is clean");
        const auto area = snap.area == CampusArea::dormitory ? CampusArea::teaching : CampusArea::dormitory;
        draft.home_form_area = area;
        draft.begin_home_area(snap);
        require(draft.pending_input(snap) && draft.home_form_area == area, "area-only draft survives reopening");
        ++snap.epoch;
        draft.begin_home_area(snap);
        require(!draft.home_area_current(snap) && draft.home_form_area == area && draft.pending_input(snap),
            "network change preserves an area draft without authorizing it");
        draft.confirm_home_area(snap);
        require(draft.home_area_current(snap) && draft.pending_input(snap), "a fresh selection confirms the network");
        snap.generation = snap.generation.value_or(0) + 1;
        require(!draft.home_area_current(snap), "a draft cannot transfer across credential changes");
        draft.finish_home_area();
        require(!draft.pending_input(snap), "discarding an area releases exit protection");
    }
    for (bool wifi : {false, true}) {
        const auto sheet = wifi ? "wifiName" : "memoryRename";
        const auto initial = wifi ? L"fixture-wlan" : L"fixture-room";
        ui.begin_network_edit(services.id, wifi, initial);
        ui.begin_confirmation();
        ui.overlays.emplace_back(sheet);
        layout();
        require(!ui.pending_input(app.snapshot()) && ui.network_edit_matches(sheet), "a prefilled name is clean");
        ui.network_name_draft.clear();
        layout();
        require(ui.pending_input(app.snapshot()), "deleting the last character is an edit");
        const auto cancel = view.widget("memory.nameCancel").action;
        close_name_editor(view.context);                                    // 按 Esc 走的就是这里
        require(ui.overlays.size() == 1 && ui.network_edit_pending(), "a dirty sheet requires explicit discard");
        ++ui.confirmation_serial;
        layout();
        cancel();
        require(ui.network_edit_pending(), "an old cancel cannot discard a reopened edit");
        ui.network_name_draft = initial;
        require(!ui.network_edit_pending(), "restoring the original label is clean");
        ui.network_name_draft = L"changed";
        ui.network_name_id = "unrelated";
        require(!ui.network_edit_pending(), "a name must match the original record");
        ui.network_name_id = services.id;
        layout();
        click("memory.nameCancel");
        require(ui.overlays.empty() && !ui.pending_input(app.snapshot()), "explicit cancel releases the edit");
        ui.clear_network_edit();
    }
    ui.network_name_id = services.id;
    ui.network_name_draft = L"Isolated network";
    ui.network_forget_epoch.reset();
    const auto label = app.network_display_name(services.id);
    const auto guard_confirmation = [&](const char* sheet, const char* confirm, const char* cancel) {
        ui.begin_confirmation();
        ui.overlays.emplace_back(sheet);
        layout();
        const auto action = view.widget(confirm).action;
        require(view.widget(confirm).enabled && ui.network_confirmation_epoch == app.snapshot().epoch, "network confirmation starts valid");
        ++*ui.network_confirmation_epoch;
        action();
        layout();
        require(!view.widget(confirm).enabled && app.remembered_networks().size() == 1 &&
            app.network_display_name(services.id) == label, "old network confirmation cannot edit or remove records");
        click(cancel);
    };
    guard_confirmation("memoryForget", "memory.forgetConfirm", "memory.forgetCancel");
    guard_confirmation("memoryRename", "memory.nameSave", "memory.nameCancel");
    guard_confirmation("memoryForgetAll", "memory.forgetAllConfirm", "memory.forgetAllCancel");
    tab(2);

    stage = "settings preferences";
    const int probes = services.probes.load(), system = services.system_probes.load();
    tab(0);
    require(view.widget("settings.automatic").checked && view.widget("settings.automatic").name == T("compact.home.autoLogin"),
            "the enabled settings switch has the same campus login name as the panel");
    const auto old_finding = view.widget("wifi.autoJoin").action;
    click("wifi.autoJoin");
    old_finding();
    require(app.wifi_preferences().auto_join, "a stale callback cannot toggle finding back off");
    const auto manage = "memory.manage." + services.id;
    const auto find_again = [&] {                                          // ⋯ 菜单里的“断网时找回它”
        set_settings_menu_selection(5);
        click(manage);
    };
    view.render("settings-wifi-460", 460, 0);
    require(view.widget("memory.detail." + services.id).text.find(T("fluent.network.found")) != std::wstring::npos &&
            app.wifi_selected(services.id), "remembered Wi-Fi participates by default");
    find_again();
    require(!app.wifi_selected(services.id) && app.wifi_selection_required(), "one choice opts a single network out");
    const auto old_manage = view.widget(manage).action;
    tab(1);
    set_settings_menu_selection(5);
    old_manage();
    set_settings_menu_selection(0);
    require(!app.wifi_selected(services.id), "a menu left over from another page cannot change the selection");
    tab(0);
    find_again();
    require(app.wifi_selected(services.id), "and the same choice opts it back in");
    click("wifi.autoJoin");
    require(!app.wifi_preferences().auto_join && !app.wifi_preferences().power_on &&
        app.wifi_selected(services.id), "finding has its own power permission and retains selected networks");
    click("settings.automatic");
    require(app.settings().mode == MonitoringMode::observe, "legacy recovery defaults to checking when off");
    tab(1);
    click("settings.background");
    require(app.settings().mode == MonitoringMode::manual && !app.next_check(), "manual mode stops checks");
    tab(0);
    click("settings.automatic");
    require(app.settings().mode == MonitoringMode::recover && !app.settings().background_checks, "manual preference retained");
    tab(1);
    click("settings.background");
    require(app.settings().background_checks && app.settings().mode == MonitoringMode::recover,
        "background preference is independent of active automatic login");

    stage = "settings websites";
    const auto choose = [&](const char* id, UINT command) {
        set_settings_menu_selection(command);
        click(id);
    };
    const auto quick = [&] { choose("probe.mode", 1); };
    const auto complete = [&] { choose("probe.mode", 2); };
    require(!scene.find("internet.strategy") && !scene.find("internet.strategy.scope") &&
            !scene.find("internet.remove.website-1"), "empty lists have neither route settings nor removable sites");
    const auto add = [&](const std::wstring& text) {
        ui.internet_url = text;
        layout();
        click("internet.add");
    };
    ui.internet_url = L"  \t\u3000";
    layout();
    require(!scene.find("internet.add") && scene.find("internet.presets"), "an all-space website is not an address");
    require(ui.internet_error.empty() && app.website_targets().empty(), "empty input cannot submit a website");
    add(L"file:///local.invalid/");
    require(view.widget("internet.url").field_error, "invalid addresses mark the inline editor");
    require(view.widget("internet.error").live && view.widget("internet.error").color == "danger",
            "website validation feedback is a live error below the card");
    require(!ui.internet_error.empty() && !ui.internet_url.empty() && app.website_targets().empty(),
        "invalid URL stays in the editor");
    tab(2);
    tab(1);
    require(ui.internet_error.empty() && ui.internet_url == L"file:///local.invalid/",
            "changing tabs dismisses the website validation message without removing the draft");
    require(!view.widget("internet.url").field_error, "the editor clears its error line with the message");
    ui.internet_url = L"pending.example";
    // 输入框里有字时按钮是“添加”，常用网址的菜单要先清空输入；草稿单独验证
    ui.internet_url.clear();
    layout();
    choose("internet.presets", 1);
    choose("internet.presets", 2);
    ui.internet_url = L"pending.example";
    layout();
    require(app.website_targets().size() == 2 && !app.website_targets()[0].enabled &&
        !app.website_targets()[1].enabled && app.snapshot().probe_mode == ProbeMode::quick &&
        ui.internet_url == L"pending.example", "presets preserve input and do not opt into checks");
    add(L"https://www.baidu.com/");
    require(ui.internet_error == "internet.duplicateOrLimit" && !ui.internet_url.empty() &&
        app.website_targets().size() == 2, "duplicate URL preserves the editor");
    require(view.widget("internet.url").field_error, "duplicate addresses mark the inline editor");
    const auto error_visible = [&] {
        const auto& viewport = scene.layers.front().viewport;
        const auto field = scene.visible_rect(view.widget("internet.url"));
        const auto message = scene.visible_rect(view.widget("internet.error"));
        return field.top >= viewport.top && field.bottom <= message.top && message.bottom <= viewport.bottom;
    };
    require(scene.layers.front().scroll > 0 && error_visible(),
            "the short page reveals the duplicate explanation together with the URL editor");
    scene.layers.front().scroll = 0;
    layout();
    require(scene.layers.front().scroll == 0 && !error_visible(),
            "later layouts respect a manual scroll away from a validation error");
    view.canvas.set_text_scale(2.f);
    layout();
    scene.layers.front().scroll = view.widget("internet.url").rect.bottom - scene.layers.front().viewport.bottom + 16;
    scene.clamp_scroll(0);
    click("internet.add");
    {
        const auto field = scene.visible_rect(view.widget("internet.url"));
        const auto& viewport = scene.layers.front().viewport;
        require(field.top >= viewport.top && field.bottom <= viewport.bottom && ui.home_focus.empty(),
                "large validation text cannot push the native editor out of the short viewport");
    }
    view.canvas.set_text_scale(1.f);
    scene.layers.front().scroll = 0;
    services.fail_write = true;
    add(L"https://library.example/");
    require(ui.internet_error == "internet.settingsWriteFailed" && !ui.internet_url.empty() &&
        app.website_targets().size() == 2, "failed persistence leaves draft and effective targets unchanged");
    require(!view.widget("internet.url").field_error, "a storage failure does not mark a valid URL");
    require(error_visible(), "storage feedback is visible without hiding the valid draft");
    scene.layers.front().scroll = 0;
    services.fail_write = false;
    click("internet.add");
    require(ui.internet_error.empty() && ui.internet_url.empty() && app.website_targets().size() == 3 &&
        app.website_targets().back().enabled && app.snapshot().probe_mode == ProbeMode::complete,
        "manual addition enables the new site and complete checks");
    const auto stale_remove = view.widget("internet.remove.website-3").action;
    click("internet.remove.website-3");
    require(app.website_targets().size() == 2 && !app.website_targets().front().enabled, "each site is removed from its own row");
    add(L"https://replacement.example/");
    stale_remove();
    require(app.website_targets().size() == 3 && app.website_targets().back().url == "https://replacement.example/",
        "old removal cannot affect a new target with a recycled identifier");
    click("internet.enabled.website-1");
    require(app.website_targets().front().enabled, "explicitly selected preset");
    choose("internet.strategy", 2);
    require(!app.website_follow_system_proxy(), "direct mode");
    choose("internet.strategy", 1);
    quick();
    require(app.website_follow_system_proxy() && app.snapshot().probe_mode == ProbeMode::quick &&
        !app.snapshot().last_report, "system mode and quick checks discard stale results after a path change");
    complete();
    ui.internet_url = L"draft.example";
    layout();
    const auto old_add = view.widget("internet.add").action;
    for (int i = 4; i <= 12; ++i) {
        add(L"https://site" + std::to_wstring(i) + L".example/");
        require((scene.find("internet.manySites") != nullptr) == (i > 4),
                "only more than three enabled websites need the extra duration hint");
        if (i < 12) {
            const auto& field = view.widget("internet.url");
            const auto rect = scene.visible_rect(field);
            const auto& pane = scene.pane(field);
            const auto added = scene.visible_rect(view.widget("internet.name.website-" + std::to_string(i)));
            require(added.top >= pane.viewport.top && added.bottom <= rect.top &&
                    rect.bottom <= pane.viewport.bottom &&
                    pane.viewport.bottom - rect.bottom <= focus_scroll_margin(field, pane) + .5f,
                    "adding rows in a short viewport keeps the new website and the entire native editor on screen");
        }
    }
    require(!scene.find("internet.url") && ui.home_focus.empty(),
            "reaching capacity leaves no pending scroll to a retired editor");
    ui.internet_url = L"thirteenth.example";
    old_add();
    layout();
    require(app.website_targets().size() == 12 && !scene.find("internet.add") &&
        ui.internet_error == "internet.duplicateOrLimit" && ui.internet_url == L"thirteenth.example",
        "the cap also applies to stale add callbacks");
    click("internet.remove.website-2");
    require(app.website_targets().size() == 11 && ui.internet_url == L"thirteenth.example",
        "removing a preset preserves a draft");
    ui.internet_url.clear();
    layout();
    choose("internet.presets", 2);
    ui.internet_url = L"thirteenth.example";
    layout();
    require(app.website_targets().size() == 12 && scene.find("internet.url") && !scene.find("internet.add") &&
        ui.internet_url == L"thirteenth.example" && ui.pending_input(app.snapshot()),
        "a final preset keeps an editable draft visible at capacity");
    const auto old_clear = view.widget("internet.clearDraft").action;
    ui.internet_url = L"changed.example";
    layout();
    old_clear();
    require(ui.internet_url == L"changed.example", "a stale clear cannot delete new input");
    click("internet.clearDraft");
    require(!ui.pending_input(app.snapshot()) && !scene.find("internet.clearDraft") &&
        app.website_targets().size() == 12, "clear releases the draft without removing saved sites");
    require(services.probes == probes && services.system_probes == system && !services.system_sites && !services.direct_sites,
        "changing targets, path or probe mode starts no requests");

    stage = "settings draft";
    click("internet.remove.website-12");
    ui.internet_url = L"thirteenth.example";
    view.render("settings-sites", 460, 430);
    scene.layers.front().scroll = 48;
    scene.clamp_scroll(0);
    const auto offset = scene.layers.front().scroll;
    require(offset > 0, "long site list scrolls");
    tab(0);
    app.set_draft("student", "isolated-editor");
    layout();
    require(app.snapshot().unsaved_changes && !scene.find("account.loginOnce"), "no login shortcut on a healthy connection");
    const auto stale_show = view.widget("account.show").action;
    const auto stale_toggle = view.widget("settings.automatic").action;
    click("account.show");
    require(ui.show_password && !view.widget("account.password").secret, "explicitly revealed password");
    view.opened.clear();
    click("settings.tab.1");
    require(view.opened == "settingsTab.1" && ui.settings_tab == 0 && app.snapshot().unsaved_changes && !ui.show_password,
        "tab changes with draft edits must first confirm and mask the password");
    view.opened.clear();
    compact_settings_discard_account(view.context);
    layout();
    tab(1);
    stale_show();
    stale_toggle();
    require(!ui.show_password && app.settings().mode == MonitoringMode::recover,
        "a hidden login page cannot reveal a password or change automatic login");
    require(!ui.show_password && ui.internet_url == L"thirteenth.example" && scene.layers.front().scroll == offset,
        "switching tabs masks the password, preserves the URL and restores scroll");
    tab(0);
    require(!scene.find("account.password") && !app.snapshot().unsaved_changes, "discard closed the account editor");
    app.set_draft("student", "isolated-editor");
    layout();
    require(view.widget("account.password").secret && app.snapshot().unsaved_changes, "reopened draft is masked");
    const auto stale_save = view.widget("account.save").action;
    const auto stale_discard = view.widget("account.discard").action;
    app.set_draft("student", "isolated-editor-next");
    stale_show();
    stale_toggle();
    stale_save();
    stale_discard();
    require(!ui.show_password && app.settings().mode == MonitoringMode::recover &&
        app.snapshot().unsaved_changes && !services.save_attempts, "stale edit actions leave the new draft intact");
    layout();
    const auto original = app.snapshot().generation;
    const auto previous_feedback = view.context.copied;
    view.context.copied = [&ui](const std::string& id) { ui.copied = id; };
    ui.copied.clear();
    click("account.save");
    require(ui.copied.empty() && ui.account_feedback == "account.saveFailed" && app.snapshot().unsaved_changes &&
        view.widget("account.feedback").text == T("account.saveFailed") &&
        app.snapshot().generation == original && services.save_attempts == 1, "save failure preserves the previous account");
    click("account.discard");
    require(!app.snapshot().unsaved_changes && app.snapshot().generation == original, "discard restores the saved account");
    services.accept_save = true;
    app.set_draft("student", "isolated-editor-updated");
    layout();
    scene.layers.front().scroll = view.widget("account.account").rect.top - scene.layers.front().viewport.top;
    scene.clamp_scroll(0);
    click("account.save");
    view.context.copied = previous_feedback;
    require(app.snapshot().generation != original && app.snapshot().mode == MonitoringMode::recover,
        "ordinary edits preserve explicitly enabled recovery");
    require(!ui.copied.empty() && !scene.find("account.password") && scene.layers.front().scroll == 0 &&
            view.widget("account.feedback").live && view.widget("account.feedback").text == T("account.savedDone"),
            "the collapsed account row announces a successful credential write");
    ui.copied.clear();
    layout();
    require(view.widget("account.feedback").text == F("fluent.account.detail", {{"account", app.snapshot().saved_account_hint}}),
            "the saved confirmation expires back to the masked account summary");

    stage = "settings general";
    tab(2);
    choose("appearance", 3);
    require(app.settings().appearance == Appearance::dark, "dark appearance");
    choose("appearance", 2);
    require(app.settings().appearance == Appearance::light, "light appearance");
    choose("appearance", 1);
    require(app.settings().appearance == Appearance::system, "system appearance");
    click("settings.launch");
    require(!app.launch_enabled() && !view.widget("settings.launch").checked &&
        scene.find("settings.launch.error"), "failed startup registration keeps the actual state");
    services.allow_launch = true;
    click("settings.launch");
    require(app.launch_enabled() && view.widget("settings.launch").checked &&
        !scene.find("settings.launch.error"), "startup reflects the injected service");
    require(!view.widget("settings.notifications").enabled && !view.widget("settings.updates.check").enabled &&
        !view.widget("settings.uninstall").enabled, "offline settings do not activate OS integrations");
    for (const auto* name : {"help", "about"}) {
        click("settings." + std::string(name));
        require(view.opened == name && ui.settings_tab == 2, "tool request keeps the active settings page");
    }

    stage = "settings account removal";
    const auto memory = services.files.at(L"network-memory.json");
    const auto samples = app.health().items().size();
    click("settings.deleteAccount");
    require(view.opened == "accountDelete", "deletion requests a confirmation first");
    ui.begin_confirmation();
    ui.overlays.emplace_back("accountDelete");
    layout();
    click("account.deleteConfirm");
    require(services.erase_attempts == 1 && !app.snapshot().has_saved && !app.snapshot().draft_complete &&
        app.health().items().size() == samples && services.files.at(L"network-memory.json") == memory &&
        app.website_targets().size() == 11 && app.launch_enabled(), "confirmed removal keeps unrelated settings and data");
    tab(0);
    require(!view.widget("settings.automatic").checked, "no automatic login without a saved account");
    app.set_draft("student", "isolated-editor-restored");
    ui.account_feedback.clear();
    layout();
    click("account.save");
    require(app.snapshot().has_saved && app.settings().mode == MonitoringMode::observe &&
        !view.widget("settings.automatic").checked, "replacement account requires explicit automatic login approval");
    for (const auto& entry : services.files)
        require(entry.second.find("isolated-editor") == std::string::npos, "draft never written to preferences or logs");
}
