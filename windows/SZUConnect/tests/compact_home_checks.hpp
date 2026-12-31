#pragma once

#include <cmath>
#include <memory>
#include <string>
#include <utility>

void compact_station_checks(View& view) {
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    const auto snapshot = view.context.app.snapshot();
    const auto presentation = status::present(status::input_from(snapshot));
    auto state = compact_status(view.context.app, snapshot, presentation);
    const std::wstring name = L"图书馆东区二层自习室靠窗及教学实验楼三楼公共无线网络连接测试";
    state.network = name;
    state.actions.clear();
    state.refresh_enabled = true;
    state.asking = false;
    ui = {};
    ui.compact = ui.anchored = true;
    const auto render = [&](motion::Position position) {
        state.line.position = position;
        ui.home_presentation = state;
        scene.reset_compact_stations();
        scene.widgets.clear();
        scene.layers.assign(1, Layer{});
        scene.right_pane.reset();
        auto& page = scene.layers.front();
        page.viewport = D2D1::RectF(0, 61, 324, 480);
        Builder body(scene, view.canvas, 0, 16, 292, 61);
        build_compact_home(body, view.context, snapshot, presentation);
        finish_compact_home(body, view.context, snapshot);
        page.content_height = body.y() - page.viewport.top;
        const float target = body.y() + scene.compact_footer_height;
        fit_compact_station_group(scene, target, true);
        view.host.access.structure_changed();
        return target;
    };
    for (const float scale : {1.f, 1.5f, 2.f}) {
        view.canvas.set_text_scale(scale);
        stage = "station group " + std::to_string(scale);
        state.checked_at.reset();
        state.elapsed.clear();
        const auto base = render(motion::Position::connected);
        const auto idle = view.widget("home.refresh").rect;
        require(idle.right - idle.left == 32 &&
                scene.hit(idle.left - 2, idle.top + 12) == nullptr,
                "an icon-only refresh does not claim an invisible label to its left");
        state.checked_at = 17280000;
        state.elapsed = compact_elapsed(state.checked_at, 17280001);
        require(render(motion::Position::connected) == base && view.widget("home.refresh").rect.right == idle.right,
                "adding a check time cannot resize the group");
        const auto& timed = view.widget("home.refresh");
        const auto time_width = view.canvas.measure(timed.text, TextStyle::caption, 10000).width;
        require(std::abs(timed.rect.right - timed.rect.left - time_width - 38) <= 2 &&
                scene.hit(timed.rect.left + 4, timed.rect.top + 12) == &timed &&
                scene.hit(timed.rect.right - 4, timed.rect.top + 12) == &timed,
                "time, 14 DIP refresh icon, gap and both padded edges share one target");
        state.elapsed = compact_elapsed(state.checked_at, *state.checked_at + kReportFreshSeconds - 1);
        require(render(motion::Position::connected) == base && view.widget("home.refresh").rect.right == idle.right,
                "a minute label cannot push the campus switch or refresh control to another row");
        state.checked_at = 17284444;
        const auto elapsed_left = view.widget("home.refresh").rect.left;
        state.cancel = state.line.busy = true;
        require(render(motion::Position::connected) == base && view.widget("home.cancel").rect.left == elapsed_left,
                "refresh to stop reserves the same time slot");
        state.cancel = state.line.busy = false;
        const auto expanded = render(motion::Position::campus);
        const auto& station = view.widget("home.station.network");
        const auto& toggle = view.widget("home.autoLogin");
        const auto& refresh = view.widget("home.refresh");
        require(toggle.text == T("compact.home.autoLogin") && toggle.name == toggle.text &&
                compact_tooltip_text(toggle) == T("compact.home.autoLoginHint") &&
                toggle.rect.right - toggle.rect.left >= design::size::toggle_w + design::size::toggle_label_gap +
                    view.canvas.measure(toggle.text, toggle.style, 10000).width,
                "the full campus switch label and verification hint survive text scaling");
        const auto initial = toggle.rect.top;
        const auto margin = refresh.rect.top - initial;
        require(station.role == Role::button && station.name == name && station.compact && station.action && station.focusable &&
                station.rect.right < view.widget("home.station.campus").rect.left,
                "station is an accessible action with its complete local name");
        require(compact_tooltip_text(station) == name, "station tooltip keeps the entire local name");
        const auto line = view.widget("home.signal").rect;
        require(station.rect.top == line.bottom + design::size::line_below &&
                station.rect.top >= line.top + design::size::line_y + 27.f + 2.8f &&
                expanded - base >= design::size::names_height + design::size::names_gap &&
                expanded - scene.compact_footer_height - station.rect.bottom >= 10.f &&
                station.rect.top == view.widget("home.station.campus").rect.top &&
                station.rect.top == view.widget("home.station.internet").rect.top,
                "a long network name clears the resting tip without shifting one label off the shared baseline");
        auto title = station;
        title.id = "home.networkName";
        require(compact_tooltip_text(title) == name, "title and station share the complete tooltip");
        title.secret = true;
        require(compact_tooltip_text(title).empty(), "sensitive labels never contribute tooltip content");
        ComPtr<IRawElementProviderSimple> provider;
        checked(view.host.node("home.station.network").As(&provider), "station UIA provider");
        require(Property(provider.Get(), UIA_NamePropertyId).string() == name, "full station in UIA");
        const auto width = station.rect.right;
        const auto content = scene.layers.front().content_height;
        const auto step = [&](float h, bool moving) {
            scene.layers.front().viewport.bottom = h;
            fit_compact_station_group(scene, h, moving);
            const auto y = toggle.rect.top;
            fit_compact_station_group(scene, h, moving);
            require(toggle.rect.top == y && refresh.rect.top - y == margin && (!moving ||
                    (scene.hit(refresh.rect.right - 10, refresh.rect.top + 10) == &refresh &&
                     scene.hit(toggle.rect.left + 10, y + 10) == &toggle)), "shared offset, hit targets and no repeated drift");
        };
        for (const auto h : {base, (base + expanded) / 2, expanded, base, expanded}) {
            step(h, true);
            if (h == expanded) {
                require(station.role == Role::button && station.kind == Kind::button && station.enabled && station.focusable && station.rect.bottom <= toggle.rect.top &&
                        toggle.rect.top == initial && scene.layers.front().content_height == content,
                        "final station line fits above the complete button group");
            } else {
                require(station.role == Role::none && station.rect.top == station.rect.bottom &&
                        toggle.rect.top < initial && toggle.rect.bottom < h, "no partially exposed station");
                require(compact_tooltip_text(station).empty(), "hidden station has no active tooltip");
                view.hidden("home.station.network");
            }
        }
        step(base, false);
        require(station.role == Role::button && toggle.rect.bottom <= base && scene.layers.front().content_height == content,
                "short static windows keep station content and pin the footer");
        if (scale == 1.f) {
            step(CompactWindow::min_height, false);
            auto& pane = scene.layers.front();
            pane.scroll = pane.content_height;
            scene.clamp_scroll(0);
            const auto visible = scene.visible_rect(station);
            require(pane.scroll > 0 && visible.top >= pane.viewport.top && visible.bottom <= pane.viewport.bottom &&
                    scene.hit(visible.left + 4, visible.top + 4) == &station &&
                    scene.hit(toggle.rect.left + 10, toggle.rect.top + 10) == &toggle,
                    "the minimum window scrolls a long station clear of the pinned footer");
        }
        require(render(motion::Position::uncertain) == expanded && !scene.find("home.station.campus") &&
                view.widget("home.station.network").rect.right == width && scene.find("home.station.internet"),
                "an unknown failure keeps both ends in place without a campus stop");
        ui.advanced_network = true;
        render(motion::Position::uncertain);
        require(view.widget("home.station.campus").focusable, "details expose the campus stop for inspection");
        const auto campus = view.widget("home.station.campus").rect;
        ui.detail_station = 1;
        render(motion::Position::uncertain);
        const auto& selected = view.widget("home.station.campus");
        require(selected.style == TextStyle::caption_strong && selected.rect.left == campus.left &&
                selected.rect.right == campus.right && view.widget("home.station.network").rect.right == width &&
                view.widget("home.station.network").style == TextStyle::caption,
                "the selected station gains weight without shifting adjacent targets");
        ui.detail_station = 0;
        ui.advanced_network = false;
        render(motion::Position::connected);
        const auto& restored = view.widget("home.autoLogin");
        const float end = restored.rect.top;
        fit_compact_station_group(scene, expanded, true);
        require(restored.rect.top > end && !scene.find("home.station.network"), "collapsed station stops exposing its name");
        fit_compact_station_group(scene, base, false);
        require(restored.rect.top == end, "collapsed group returns to rest");
        ui.home_reduced_motion = true;
        render(motion::Position::network);
        fit_compact_station_group(scene, base, true);
        require(!scene.compact_stations.end && view.widget("home.station.network").role == Role::button &&
                view.widget("home.autoLogin").rect.bottom <= base, "reduced motion keeps the final layout");
        ui.home_reduced_motion = false;
        ui.auto_login_prompt = true;
        render(motion::Position::network);
        for (const auto id : {"home.station.network", "home.station.campus", "home.station.internet"}) {
            const auto& label = view.widget(id);
            require(label.kind == Kind::text && label.role == Role::text && !label.focusable && !label.action,
                    "the account editor keeps its station labels readable without inert tab stops");
        }
        require(compact_tooltip_text(view.widget("home.station.network")) == name,
                "the editor still exposes the full network name");
        require(view.widget("account.account").detail == T("dashboard.accountPlaceholder") &&
                view.widget("account.password").detail == T("account.passwordLabel") &&
                view.widget("account.password").text.empty(),
                "the stand-in editor identifies empty fields without copying password text");
        ui.auto_login_prompt = false;
        render(motion::Position::network);
        require(view.widget("home.station.network").focusable && view.widget("home.station.network").action,
                "closing the editor restores the station action");
        render(motion::Position::disconnected);
        require(!scene.find("home.station.network") && !scene.find("home.station.campus") &&
                !scene.find("home.station.internet"), "disconnected network has no stale station labels");
    }
    view.canvas.set_text_scale(1);
}

void check_compact_edit_pair(const View& view, const char* field_id, const char* action_id) {
    const auto& field = view.widget(field_id);
    const auto& action = view.widget(action_id);
    const float height = field.rect.bottom - field.rect.top;
    require(field.kind == Kind::field && height >= view.canvas.line_height(TextStyle::body) + 8.f - .01f &&
            field.rect.top == action.rect.top && field.rect.bottom == action.rect.bottom &&
            field.rect.right < action.rect.left, std::string("edit and adjacent action fit ") + field_id);
}

void compact_search_focus_checks(View& view) {
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    ui = {};
    ui.compact = ui.history_searching = true;
    ui.page = Page::records;
    for (const float scale : {1.f, 1.5f, 2.f, 2.25f}) {
        stage = "short history search " + std::to_string(scale);
        view.canvas.set_text_scale(scale);
        view.layout(300, 540);
        const auto edit = view.widget("records.search").rect;
        const float field_height = edit.bottom - edit.top;
        const float viewport = std::max(52.f, field_height);
        const float height = ui.toolbar_height + viewport;
        ui.home_focus = "records.search";
        ui.search.clear();
        view.layout(300, height);
        for (const auto* input : {L"网", L"网络", L"网络连接"}) {
            ui.history_offset = 32;
            ui.history_limit = 24;
            ui.edit_history_search(input, scene.layers.front());
            require(ui.history_offset == 0 && ui.history_limit == 8 && ui.search == input,
                    "search restarts at the first result");
            view.layout(300, height);
            check_compact_edit_pair(view, "records.search", "records.closeSearch");
            const auto& field = view.widget("records.search");
            const auto& pane = scene.pane(field);
            const auto rect = scene.visible_rect(field);
            require(pane.scroll > 0 && rect.top >= pane.viewport.top && rect.bottom <= pane.viewport.bottom &&
                    focus_scroll_margin(field, pane) == (viewport - field_height) / 2 && compact_tooltip_text(field).empty(),
                    "short search keeps the complete edit in view after each character");
        }
        view.click("records.closeSearch");
        view.layout(300, height);
        require(!ui.history_searching && ui.search.empty() && !scene.find("records.search") &&
                view.widget("records.openSearch").focusable, "closing search restores a reachable action");
        ui.history_searching = true;
    }
    ui = {};
    ui.compact = true;
    ui.tool = "help";
    ui.help_search = L"tun";
    view.layout(400, 580);
    const auto& search = view.widget("help.search");
    const auto& clear = view.widget("help.search.clear");
    require(search.kind == Kind::field && search.compact && search.rect.top == clear.rect.top &&
            search.rect.bottom == clear.rect.bottom && clear.rect.left > search.rect.left + 48 &&
            clear.rect.right <= search.rect.right && clear.action && clear.focusable &&
            search.rect.bottom - search.rect.top >= view.canvas.line_height(TextStyle::body) + 8.f - .01f,
            "help search keeps the clear action inside the right edge at large text sizes");
    require(view.widget("help.search").rect.bottom <= ui.toolbar_height, "fixed help edit stays above the body");
    ui = {};
    ui.compact = ui.anchored = true;
    view.canvas.set_text_scale(1);
    view.layout(300, 240);
}

struct HomeTimerWindow {
    HWND hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    HomeTimerWindow() { require(hwnd != nullptr, "isolated timer window"); }
    ~HomeTimerWindow() { DestroyWindow(hwnd); }
};

void compact_busy_quick_checks(View& host) {
    stage = "cold start quick check";
    HomeTimerWindow window;
    auto services = std::make_unique<Services>(Scenario::daily);
    auto* fake = services.get();
    fake->files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"manual","area":"automatic","probeMode":"quick"})";
    fake->block_probe = true;
    AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    View panel(app, host.context.hwnd, host.imaging, host.output);
    panel.layout(300, 300);
    require(app.offline_smoke() && !app.last_checked() && !app.system_checked_at() &&
            app.settings().probe == ProbeMode::quick && !app.next_check(), "isolated quick check without a prior result");
    const auto settings = fake->files.at(L"settings.json");
    const auto check = panel.widget("home.action.check").action;
    const auto signal = panel.widget("home.signal").action;
    const auto wait_busy = [&](int round) {
        const auto started = [&] {
            app.on_changed();
            return fake->probes == round && app.snapshot().busy && app.system_checked_mode() == ProbeMode::quick;
        };
        wifiruntime::wait_for(started);
        require(started() && app.active_check(), "quick check on a blocked physical route");
        return app.active_check();
    };
    const auto drain = [&] {
        const auto done = [&] {
            app.on_changed();
            return !app.worker_active() && !app.snapshot().busy && !app.active_check() && !app.system_connectivity_running();
        };
        wifiruntime::wait_for(done);
        require(done(), "quick check worker released");
    };
    panel.click("home.action.check");
    const auto first = wait_busy(1);
    panel.ui.home_last_check = 0;
    check();
    signal();
    panel.render("c1-busy-quick-300", 300, 0);
    require(panel.ui.home_presentation && panel.ui.home_presentation->line.probing &&
            panel.ui.home_presentation->revision.check == first && !panel.widget("home.signal").enabled &&
            !panel.host.scene.find("home.refresh") && panel.widget("home.cancel").enabled,
            "only the explicit stop remains active while checking");
    const auto stop = panel.widget("home.cancel").action;
    panel.ui.home_last_check = GetTickCount64();
    panel.click("home.cancel");
    require(app.active_check() == first && fake->probes == 1 && fake->system_probes == 1 &&
            !fake->cancelled_probes, "rapid repeats and a disabled signal never interrupt the first round");
    panel.ui.home_last_check = 0;
    panel.click("home.cancel");
    drain();
    require(fake->cancelled_probes == 1 && !app.snapshot().last_report && !app.last_checked() &&
            !app.system_checked_at() && app.snapshot().status == EngineStatus::cancelled,
            "an explicit stop rejects the late physical success and invalidates the system result");
    panel.layout(300, 300);
    panel.ui.home_last_check = 0;
    panel.click("home.signal");
    const auto second = wait_busy(2);
    panel.ui.home_last_check = 0;
    stop();
    require(first != second && app.active_check() == second && !app.last_checked(),
            "a delayed stop cannot affect the new signal-line check");
    fake->block_probe = false;
    drain();
    require(fake->probes == 2 && fake->system_probes == 2 && fake->cancelled_probes == 1 &&
            app.snapshot().last_report && app.snapshot().last_report->mode == ProbeMode::quick &&
            app.snapshot().online && fake->files.at(L"settings.json") == settings &&
            !fake->save_attempts && !fake->evidence().fake_auth_submissions && !app.next_check(),
            "only the new quick result is accepted with unchanged preferences and no login");
    app.shutdown();
}

void compact_dirty_area_checks(View& host) {
    stage = "home selection with unsaved credentials";
    HomeTimerWindow window;
    auto services = std::make_unique<Services>(Scenario::timeout);
    auto* fake = services.get();
    fake->files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"recover","area":"automatic","probeMode":"complete"})";
    NetworkMemory memory("00112233445566778899aabbccddeeff");
    memory.remember(fake->wifi().descriptor, "", true, true, AppController::wall_now(), fake->id);
    fake->files[L"network-memory.json"] = memory.encode();
    AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    const auto drain = [&] {
        wifiruntime::wait_for([&] {
            app.on_changed();
            return !app.worker_active() && !app.snapshot().busy && !app.system_connectivity_running();
        });
        app.on_changed();
    };
    require(app.offline_smoke() && app.check_complete(), "start only the injected offline probe");
    drain();
    require(app.snapshot().can_verify_campus && app.verify_campus_service(), "check both simulated entries without a login");
    drain();
    const auto initial = app.snapshot();
    require(initial.mode == MonitoringMode::recover && initial.area == CampusArea::automatic &&
            initial.needs_selection && initial.has_saved && !initial.busy && !initial.online,
            "remembered physical connection needs a fresh area choice");
    const auto previous = fake->files.at(L"settings.json");
    const int probes = fake->probes, system = fake->system_probes, discoveries = fake->discoveries;
    app.set_draft("fixture-replacement", "fixture-draft-only");
    for (const auto area : {CampusArea::teaching, CampusArea::dormitory}) for (bool suspended : {false, true}) {
        View panel(app, host.context.hwnd, host.imaging, host.output);
        auto& ui = panel.ui;
        ui.home_form_suspended = suspended;
        panel.layout(300, 480);
        panel.click(area == CampusArea::teaching ? "home.action.teaching" : "home.action.dormitory");
        require(app.snapshot().area == initial.area && app.settings().area == initial.area &&
                app.snapshot().generation == initial.generation && app.snapshot().unsaved_changes &&
                fake->files.at(L"settings.json") == previous && !app.worker_active() &&
                fake->probes == probes && fake->system_probes == system && fake->discoveries == discoveries &&
                !fake->save_attempts && !fake->evidence().fake_auth_submissions,
                "choosing an area with unsaved credentials cannot pair it with the saved account");
        require(ui.home_area_pending(app.snapshot()) && ui.home_form_area == area &&
                (suspended ? panel.opened == "reviewPanelArea" : ui.auto_login_prompt),
                "both area actions request a joint review in the active editor");
    }
    app.discard_draft();
    app.pause();
    View settings(app, host.context.hwnd, host.imaging, host.output);
    UiState panel;
    panel.begin_home_area(app.snapshot());
    panel.home_form_area = CampusArea::teaching;
    settings.context.panel = &panel;
    settings.ui.page = Page::settings;
    settings.ui.tool = "settings";
    settings.ui.anchored = false;
    settings.ui.settings_guard_expanded = true;
    settings.layout(460, 720);
    settings.click("guard.pause");
    require(settings.opened == "reviewPanelArea" && app.snapshot().paused && panel.home_area_pending(app.snapshot()) &&
            app.snapshot().area == initial.area && fake->files.at(L"settings.json") == previous &&
            !fake->save_attempts && !fake->evidence().fake_auth_submissions,
            "resuming with a pending area opens review and keeps the user pause");
    app.shutdown();
}

#include "compact_home_gallery.hpp"

void compact_home_checks(View& view) {
    compact_home_gallery(view);
    compact_dirty_area_checks(view);
    compact_busy_quick_checks(view);
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    auto& app = view.context.app;
    require(app.offline_smoke(), "home checks require isolated services");
    const auto saved_ui = ui;
    const auto snapshot = app.snapshot();
    const auto saved_opened = view.opened;
    ui = {};
    ui.compact = ui.anchored = true;
    stage = "home control order";
    view.layout(300, 200);
    const auto targets = scene.focus_order();
    require(targets.size() == 4 && targets[0]->id == "compact.more" && targets[1]->id == "home.signal" &&
            targets[2]->id == "home.autoLogin" && targets[3]->id == "home.refresh", "compact keyboard order");
    const auto& title = view.widget("status.headline");
    const auto& subtitle = view.widget("home.networkName");
    const auto& more = view.widget("compact.more");
    const auto& signal = view.widget("home.signal");
    require(title.rect.left == subtitle.rect.left && title.rect.right < more.rect.left &&
            title.rect.bottom <= subtitle.rect.top && subtitle.rect.bottom <= signal.rect.top &&
            more.rect.bottom < signal.rect.top && signal.rect.left == 0 && signal.rect.right == 300,
            "drag area and status line have distinct bounds");
    require(!scene.find("home.station.campus") && !scene.find("home.station.internet"), "quiet when online");
    require(!scene.hit(20, 15) && scene.hit(100, signal.rect.top + 12) == &signal, "title drag does not start a check");
    require(scene.hit(257, 13) == &more && scene.hit(287, 43) == &more &&
            !scene.hit(255, 28) && !scene.hit(289, 28), "the 32 DIP ellipsis keeps its 12 DIP outer margins clear for dragging");
    ui.update_available = true;
    ui.update_version = L"1.2.99";
    view.render("daily-update-300", 300, 0, false, 192, 1.5f);
    require(scene.hit(280, 20) == &view.widget("compact.more"), "the update badge remains part of the menu target");
    require(view.widget("home.update").text.find(ui.update_version) != ui.update_version.npos, "version notice");
    view.click("home.update.view");
    require(view.opened == "updates", "the home notice opens release notes without starting a download");
    view.click("home.update.dismiss");
    require(view.opened == "dismissUpdate", "dismiss update command");
    auto previous_release = view.widget("home.update.view").action;
    auto previous_dismiss = view.widget("home.update.dismiss").action;
    view.opened.clear();
    ui.update_checking = true;
    view.layout(300, 360);
    require(!view.widget("home.update.view").enabled && !view.widget("home.update.dismiss").enabled,
            "update actions paused during refresh");
    previous_release();
    previous_dismiss();
    ui.update_checking = false;
    ++ui.update_offer_id;
    previous_release();
    previous_dismiss();
    require(view.opened.empty(), "a refreshed offer for the same version retires both home actions");
    --ui.update_offer_id;
    ui.update_version = L"1.3.0";
    previous_release();
    previous_dismiss();
    require(view.opened.empty(), "previous version cannot act on new download");
    ui.update_dismissed = true;
    view.layout(300, 360);
    require(!scene.find("home.update") && !scene.find("home.update.dismiss"), "update hidden after dismissal");
    ui.copied = "home.update.dismissFailed";
    view.layout(300, 360);
    require(view.widget("home.update.feedback").role == Role::status && !scene.find("home.update.dismiss"),
            "a failed write leaves feedback where the update was dismissed");
    ui.copied.clear();
    view.layout(300, 360);
    require(!scene.find("home.update.feedback"), "temporary update feedback clears");
    ui.update_dismissed = ui.update_available = false;
    ui.anchored = false;
    view.layout(300, 360);
    const auto& menu_rect = view.widget("compact.more").rect;
    require(menu_rect.left == 256 && menu_rect.top >= ui.caption_height &&
            menu_rect.left >= view.widget("compact.close").rect.left &&
            menu_rect.bottom < view.widget("home.signal").rect.top &&
            scene.hit(menu_rect.left + 12, menu_rect.top + 12) == &view.widget("compact.more"),
            "the detached menu drops below close without moving sideways");
    view.click("compact.close");
    require(view.opened == "closeWindow", "close requests use the guarded host path");
    const auto old_close = view.widget("compact.close").action;
    const auto old_minimize = view.widget("compact.minimize").action;
    const auto old_maximize = view.widget("compact.maximize").action;
    ui.anchored = true;
    view.opened.clear();
    view.layout(324, 148);
    old_close();
    old_minimize();
    old_maximize();
    require(view.opened.empty() && !scene.find("compact.close") && !scene.find("compact.minimize") &&
            !scene.find("compact.maximize") && !scene.find("frame.close") &&
            scene.hit(300, 26) == &view.widget("compact.more"), "reattachment retires all detached caption actions");
    compact_station_checks(view);
    compact_search_focus_checks(view);
    stage = "home layout";
    ui.anchored = false;
    for (float width : {660.f, 780.f}) {
        view.layout(width, 144);
        const auto& pane = scene.layers.front();
        require(ui.home_inline_footer && pane.content_height <= pane.viewport.bottom - pane.viewport.top &&
                view.widget("home.signal").rect.bottom + 8 <= pane.viewport.bottom,
                "the short wide home has room for the entire signal and its margin without scrolling");
    }
    for (float scale : {1.0f, 1.5f, 2.0f}) {
        view.canvas.set_text_scale(scale);
        for (float width : {300.0f, 324.0f, 375.0f, 559.0f, 560.0f, 680.0f}) {
            ui.anchored = width <= 324;
            view.layout(width, 500);
            view.geometry(width, 500);
            const auto& toggle = view.widget("home.autoLogin");
            const auto& check = view.widget("home.refresh");
            const auto& menu = view.widget("compact.more");
            const auto& name = view.widget("home.networkName");
            if (!ui.anchored) {
                const auto& status = view.widget("status.headline");
                require(menu.rect.right == width - 12 && menu.rect.top >= ui.caption_height &&
                        menu.rect.bottom < view.widget("home.signal").rect.top &&
                        name.rect.right < menu.rect.left && name.rect.top >= ui.caption_height &&
                        (status.rect.top >= ui.caption_height ||
                         view.canvas.measure(status.text, status.style, 10000).width + status.rect.left <
                            view.widget("compact.minimize").rect.left),
                        "status and network stay clear of both rows of controls");
            }
            require(toggle.scrolls == check.scrolls &&
                    ((toggle.rect.right < check.rect.left && toggle.rect.top == check.rect.top &&
                      toggle.rect.bottom == check.rect.bottom) || toggle.rect.bottom < check.rect.top),
                    "time and toggle stay clear at all text sizes");
            require(ui.home_inline_footer ? (name.rect.right < toggle.rect.left && check.rect.right < menu.rect.left) :
                    (!check.scrolls && check.rect.top >= scene.layers.front().viewport.bottom && check.rect.bottom <= 500),
                    "wide header has no overlap");
            if (ui.home_inline_footer)
                require(check.rect.top + check.rect.bottom == menu.rect.top + menu.rect.bottom &&
                        toggle.rect.top + toggle.rect.bottom == menu.rect.top + menu.rect.bottom,
                        "inline switch, refresh and menu share one vertical center at each text size");
        }
        ui.advanced_network = true;
        view.layout(680, 600);
        const auto threshold = scene.compact_fixed_header_min;
        require(threshold > 144 && scene.right_pane && ui.was_showing_history && ui.was_showing_details,
                "wide details expose a measured split threshold");
        for (const auto h : {threshold - 1, threshold, threshold + 1, threshold - 1}) {
            ui.history_hover = 0;
            view.layout(680, h);
            const bool split = h >= threshold;
            const auto& line = view.widget("home.signal");
            require(scene.compact_fixed_header_min == threshold && scene.right_pane.has_value() == split &&
                    ui.was_showing_history == split && ui.was_showing_details && scene.signal_input &&
                    bool(scene.signal_input->history) == split && bool(ui.home_presentation->line.history) == split,
                    "timeline and active list agree in both directions at the measured threshold");
            require(split ? (!line.focusable && !line.action) :
                        (line.focusable && line.action && !ui.history_hover && !scene.signal_input->marker &&
                         view.widget("home.networkName").text == ui.home_presentation->subtitle),
                    "short network views restore accessible live checking and clear stale timeline focus");
        }
        ui.advanced_network = false;
        ui.page = Page::records;
        view.layout(680, threshold - 1);
        require(!scene.right_pane && ui.was_showing_history && !ui.was_showing_details &&
                scene.signal_input && scene.signal_input->history && !view.widget("home.signal").action,
                "history alone retains timeline interaction at a short height");
        ui.page = Page::connection;
        view.layout(680, 500);
    }

    const auto presentation = status::present(status::input_from(snapshot));
    const auto actual = compact_status(app, snapshot, presentation);
    ui = {};
    ui.compact = ui.anchored = true;
    ui.home_presentation = actual;
    ++ui.home_presentation->revision.epoch;
    scene.widgets.clear();
    Builder b(scene, view.canvas, 0, 16, 268, 0);
    build_compact_home(b, view.context, snapshot, presentation);
    finish_compact_home(b, view.context, snapshot);
    auto stale_toggle = view.widget("home.autoLogin").action;
    stale_toggle();
    require(app.settings().mode == snapshot.mode && !ui.auto_login_prompt, "ignore a previous network's switch action");
    ui.home_presentation->asking = true;
    ui.home_presentation->network = L"SZU_WLAN";
    ui.home_presentation->question = F("compact.state.trustQuestion", {{"name", "SZU_WLAN"}});
    ui.home_presentation->explanation = T("compact.state.confirmSchool");
    ui.home_presentation->actions = {{"deny", "compact.state.deny"}, {"once", "compact.state.once"},
                                     {"allow", "compact.state.allow"}};
    for (const float scale : {1.f, 1.5f}) {
        view.canvas.set_text_scale(scale);
        scene.widgets.clear();
        Builder prompt(scene, view.canvas, 0, design::size::pad, kPanel - 2 * design::size::pad, 0);
        build_compact_home(prompt, view.context, snapshot, presentation);
        const auto& question = view.widget("home.question");
        const auto& note = view.widget("home.explanation");
        const float width = question.rect.right - question.rect.left;
        const float full = view.canvas.measure(question.text, question.style, prompt.width()).height;
        require(question.name == ui.home_presentation->question && question.text == question.name &&
                question.role == Role::heading && question.rect.left == note.rect.left &&
                std::abs(view.canvas.measure(question.text, question.style, width).height - full) < .01f &&
                std::abs(note.rect.top - question.rect.top - full - 2) < .01f &&
                note.rect.bottom < view.widget("home.action.deny").rect.top,
                "balanced network question preserves the full accessible title, row count and control positions");
        require(scale == 1.f ? width == prompt.width() : width < prompt.width() - 12,
                "only the enlarged two-line trust question needs its short final line rebalanced");
    }
    view.canvas.set_text_scale(2.f);
    scene.widgets.clear();
    b.set_y(0);
    build_compact_home(b, view.context, snapshot, presentation);
    finish_compact_home(b, view.context, snapshot);
    const auto& deny = view.widget("home.action.deny");
    const auto& once = view.widget("home.action.once");
    const auto& allow = view.widget("home.action.allow");
    require(scene.find("home.autoLogin") && (deny.rect.right <= once.rect.left || deny.rect.bottom < once.rect.top) &&
            (once.rect.right <= allow.rect.left || once.rect.bottom < allow.rect.top), "trust action layout at 200%");
    auto stale_deny = deny.action;
    stale_deny();
    require(!ui.home_denied_epoch && app.snapshot().memory_count == snapshot.memory_count,
            "an old decision cannot dismiss the new prompt");
    require(!scene.find("home.insecure"), "teaching authorization has no dormitory warning");
    auto dorm = snapshot;
    dorm.dormitory_required = true;
    scene.widgets.clear();
    b.set_y(0);
    build_compact_home(b, view.context, dorm, presentation);
    require(view.widget("home.insecure").rect.bottom < view.widget("home.action.deny").rect.top &&
            view.widget("home.insecure").text == T("compact.home.insecure"),
            "automatic dormitory routing warns before a trust decision");
    auto login = actual;
    login.actions = {{"loginForm", "compact.state.loginForm"}};
    login.system_only = login.cancel = false;
    auto candidate = snapshot;
    candidate.network_available = candidate.draft_complete = true;
    candidate.mode = MonitoringMode::manual;
    require(compact_can_login_once(candidate, login), "one-time login in manual mode with evidence");
    candidate.mode = MonitoringMode::recover;
    require(compact_can_login_once(candidate, login), "one-time login with automatic recovery configured");
    candidate.mode = MonitoringMode::observe;
    require(!compact_can_login_once(candidate, login), "monitoring cannot submit credentials");
    candidate.mode = MonitoringMode::manual;
    candidate.paused = true;
    require(!compact_can_login_once(candidate, login), "paused login cannot be invoked");
    candidate.paused = false;
    candidate.cooldown_remaining = 10;
    require(!compact_can_login_once(candidate, login), "login cooldown respected");
    candidate.cooldown_remaining.reset();
    login.system_only = true;
    require(!compact_can_login_once(candidate, login), "system result alone cannot offer login");
    app.set_draft("student", "isolated-draft");
    ui.auto_login_prompt = true;
    view.layout(300, 520);
    const auto& password = view.widget("account.password");
    const auto& eye = view.widget("account.show");
    require(password.kind == Kind::field && password.secret && eye.rect.top >= password.rect.top &&
            eye.rect.bottom <= password.rect.bottom && eye.rect.right <= password.rect.right &&
            eye.rect.left > password.rect.left + 48 && eye.action && eye.focusable,
            "the password reveal action stays inside the right edge of the review field");
    auto old_eye = view.widget("account.show").action;
    auto old_cancel = view.widget("account.cancel").action;
    auto old_save = view.widget("account.save").action;
    const auto previous_generation = app.snapshot().generation;
    app.set_draft("fixture-next", "fixture-next-draft");
    old_eye();
    old_cancel();
    old_save();
    require(ui.auto_login_prompt && !ui.show_password && app.snapshot().unsaved_changes &&
            previous_generation == app.snapshot().generation && app.draft().account == "fixture-next",
            "callbacks from another draft cannot expose, discard or persist edits in the same form");
    view.layout(300, 520);
    old_eye = view.widget("account.show").action;
    old_cancel = view.widget("account.cancel").action;
    ++ui.home_form_generation;
    old_eye();
    old_cancel();
    require(ui.auto_login_prompt && !ui.show_password && app.snapshot().unsaved_changes,
            "dismissed form cannot expose or discard a new draft");
    ui.home_form_area = CampusArea::dormitory;
    ui.home_form_suspended = true;
    ui.show_password = true;
    view.layout(300, 460);
    require(!ui.auto_login_prompt && !ui.show_password && !scene.find("account.password") &&
            app.snapshot().unsaved_changes, "only one editor owns the active draft");
    require(ui.home_area_pending(app.snapshot()) && !scene.find("home.accountDraft"), "suspended area stays private");
    ui.home_form_suspended = false;
    view.layout(300, 460);
    view.click("home.accountDraft");
    require(ui.auto_login_prompt && ui.home_area_pending(app.snapshot()) && !ui.show_password,
            "return to pending area when status has recovered");
    view.layout(300, 460);
    view.click("account.cancel");
    require(!ui.home_area_pending(app.snapshot()) && app.snapshot().unsaved_changes,
            "explicit cancel clears pending area and retains the pre-existing draft");
    stage = "resume a credential-only draft";
    view.layout(300, 460);
    const auto old_reopen = view.widget("home.accountDraft").action;
    require(view.widget("home.accountDraft").name == T("compact.home.continueAccount") &&
            !scene.find("account.password"), "credentials have a private, independent return path");
    ui.page = Page::records;
    view.layout(300, 460);
    old_reopen();
    require(!scene.find("home.accountDraft") && !ui.auto_login_prompt && app.snapshot().unsaved_changes,
            "record navigation preserves the draft without exposing an editor");
    ui.page = Page::connection;
    app.set_draft("fixture-next", "newer-fixture");
    old_reopen();
    require(!ui.auto_login_prompt, "a retained reopen action cannot edit a later draft");
    view.layout(300, 460);
    view.click("home.accountDraft");
    view.layout(300, 460);
    require(ui.auto_login_prompt && !ui.show_password && view.widget("account.password").secret &&
            compact_tooltip_text(view.widget("account.password")).empty() && app.snapshot().unsaved_changes &&
            app.settings().mode == snapshot.mode && app.snapshot().generation == previous_generation,
            "the current draft reopens masked without saving or changing automation");
    view.click("account.cancel");
    app.discard_draft();
    view.layout(300, 460);
    require(!scene.find("home.accountDraft") && !ui.auto_login_prompt, "discard removes the draft action");
    ui = saved_ui;
    view.opened = saved_opened;
    view.canvas.set_text_scale(1);
    view.layout(300, 240);
}

void compact_setup_checks(View& view, Services& services, bool enable) {
    auto& ui = view.ui;
    auto& app = view.context.app;
    const auto initial = app.snapshot();
    require(app.offline_smoke() && !initial.has_saved && initial.mode == MonitoringMode::manual &&
            initial.online && app.should_offer_account(), "fresh setup with an online report");
    services.accept_save = true;
    view.render(enable ? "setup-automatic-324" : "setup-save-324", 324, 0, false, 192, enable ? 1.0f : 2.0f);
    require(ui.auto_login_prompt && ui.home_enable_after_save && !view.widget("account.enable").enabled &&
            view.widget("account.password").secret, "setup appears after an online report");
    const auto& heading = view.widget("account.formTitle");
    const auto& account = view.widget("account.account");
    const float original = view.canvas.measure(heading.text, heading.style, account.rect.right - account.rect.left).height;
    require(heading.text == heading.name && heading.role == Role::heading &&
            heading.rect.left == account.rect.left && heading.rect.right <= account.rect.right &&
            std::abs(view.canvas.measure(heading.text, heading.style, heading.rect.right - heading.rect.left).height - original) < .01f &&
            std::abs(account.rect.top - heading.rect.top - original - 8) < .01f,
            "setup heading retains its full text and the original gap above the account field at both scales");
    require(!view.host.scene.find("account.show") && !view.host.scene.find("guard.area") &&
            !view.host.scene.find("account.save") && !view.host.scene.find("home.autoLogin") &&
            view.widget("account.later").enabled, "first use asks only for credentials and a deliberate choice");
    if (enable) app.set_draft("student", "");
    else ui.home_form_area = CampusArea::teaching;
    view.layout(300, 540);
    const auto prior = app.draft_revision();
    const auto files = services.files;
    view.click("account.later");
    view.layout(300, 540);
    require(!ui.auto_login_prompt && !ui.show_password && !view.host.scene.find("account.password") &&
            app.draft_revision() == prior && app.snapshot().area == initial.area && services.files == files &&
            (enable ? app.draft().account == "student" : ui.home_area_pending(app.snapshot())),
            "later preserves partial account or area-only edits without persisting");
    view.click("home.accountDraft");
    view.layout(300, 540);
    require(ui.auto_login_prompt && view.widget("account.password").secret &&
            (enable || ui.home_form_area == CampusArea::teaching), "resume partial setup with protected inputs");
    app.set_draft("student", "isolated-setup");
    view.layout(300, 540);
    view.click("account.later");
    view.layout(300, 540);
    view.click("home.accountDraft");
    view.layout(300, 540);
    require(ui.auto_login_prompt && ui.home_enable_after_save && view.widget("account.enable").enabled &&
            !services.save_attempts && !app.snapshot().has_saved && !view.ui.show_password,
            "return to first use keeps Save and Enable explicit, without persisting anything");
    if (enable) {
        ++ui.home_form_revision.epoch;
        view.click("account.enable");
        require(ui.account_feedback == "compact.home.changed" && ui.auto_login_prompt &&
                !services.save_attempts && !app.snapshot().has_saved && app.settings().mode == initial.mode,
                "network change requires a new setup decision");
        view.layout(300, 540);
    } else {
        ui.home_form_area = CampusArea::teaching;
        ++ui.home_area_baseline->epoch;
        view.layout(300, 540);
        auto old_save = view.widget("account.save").action;
        view.click("account.save");
        old_save();
        require(ui.account_feedback == "compact.home.changed" && ui.auto_login_prompt && !services.save_attempts &&
                ui.home_area_current(app.snapshot()) && ui.home_area_pending(app.snapshot()),
                "review a retained area after network change before saving");
        services.fail_write = true;
        view.layout(300, 540);
        view.click("account.save");
        services.fail_write = false;
        require(ui.account_feedback == "compact.home.areaFailed" && ui.auto_login_prompt &&
                app.snapshot().area == initial.area && ui.home_area_pending(app.snapshot()) &&
                !app.snapshot().has_saved && app.snapshot().unsaved_changes && services.save_attempts == 0,
                "failed area persistence leaves the previous region active and the new draft unsaved");
        view.layout(300, 540);
    }
    view.click(enable ? "account.enable" : "account.save");
    view.layout(300, 360);
    const auto after = app.snapshot();
    require(!ui.home_area_baseline && after.area == (enable ? initial.area : CampusArea::teaching),
            "successful retry clears the pending area and preserves the intended selection");
    require(services.save_attempts == 1 && after.has_saved && !after.unsaved_changes &&
            !ui.auto_login_prompt && !app.should_offer_account() && !view.host.scene.find("account.password"),
            "saved account closes setup without hidden editors");
    require(after.mode == (enable ? MonitoringMode::recover : MonitoringMode::manual) &&
            view.widget("home.autoLogin").checked == enable && app.settings().mode == after.mode,
            "only explicit enable turns on login");
    require(after.memory_count == initial.memory_count && after.trusted == initial.trusted &&
            !services.evidence().fake_auth_submissions && !services.evidence().fake_wifi_calls,
            "setup never submits credentials, grants trust or joins a network");
    for (const auto& entry : services.files)
        require(entry.second.find("isolated-setup") == std::string::npos, "no credentials in preferences or records");
}
