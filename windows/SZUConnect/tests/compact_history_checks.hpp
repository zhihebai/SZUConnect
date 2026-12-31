#pragma once
#include <cmath>

#include <algorithm>
#include <array>
#include <ctime>
#include <memory>
#include <optional>
#include <string>
#include <utility>

void layout_network(View& view, const EngineSnapshot& snap) {
    auto& scene = view.host.scene;
    scene.widgets.clear();
    const auto saved_pane = scene.right_pane;
    scene.right_pane.emplace();
    Builder panel(scene, view.canvas, 0, 16, 268, 0);
    build_compact_network(panel, view.context, snap, status::present(status::input_from(snap)));
    scene.right_pane = saved_pane;
}

void compact_dual_observations(View& view) {
    stage = "unresolved login route in network details";
    auto& app = view.context.app;
    auto snap = app.snapshot();
    require(app.network().path.physical_candidates.size() == 2 && snap.authentication_route,
        "a dual fixture initially has two observed adapters and an explicit login route");
    snap.authentication_route.reset();
    snap.multiple_networks = false;
    snap.can_trust = snap.can_remember = true;
    snap.remembered = snap.trusted = false;
    snap.auto_login = AutoLoginState::ready;
    const auto display = compact_status(app,snap,status::present(status::input_from(snap)));
    layout_network(view,snap);
    const auto& scene = view.host.scene;
    require(compact_initial_station(display,snap) == 0 &&
        view.widget("network.station.access").name.find(T("compact.station.pending")) != std::wstring::npos &&
        view.widget("network.environment.authorization").text == T("compact.history.waiting") &&
        !scene.find("network.environment.authenticationTarget") && !scene.find("network.verify") &&
        !scene.find("network.once") && !scene.find("network.remember") && scene.find("network.identify"),
        "two observed adapters without an identified login route never inherit a target or permission controls");
}

void trust_menu_checks(View& parent) {
    stage = "temporary trust in connection actions";
    auto services = std::make_unique<Services>(Scenario::daily);
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services));
    app.start();
    app.check();
    wifiruntime::wait_for([&] {
        app.on_changed();
        return fake->probes > 0 && !app.snapshot().busy && !app.worker_active() && !app.system_connectivity_running();
    });
    View detail(app, parent.host.window, parent.imaging, parent.output);
    detail.ui.advanced_network = true;
    const auto id = app.current_network_record_id();
    const auto mode = app.snapshot().mode;
    require(id && app.snapshot().remembered && app.trust(), "remembered network also has a temporary grant");
    detail.layout(300,620);
    require(!detail.host.scene.find("network.revoke") && detail.host.scene.find("network.more"),
            "temporary revocation is not a permanent detail row");
    const auto& access = detail.widget("network.station.access");
    const auto station = detail.host.scene.visible_rect(access);
    const float middle = (station.top + station.bottom) / 2;
    require(access.anchor == "station.row.0" && detail.widget("network.more").anchor == "station.body.0" &&
            detail.widget("network.station.campus").anchor == "station.row.1" &&
            detail.widget("network.station.internet").anchor == "station.row.2",
            "detail headers and the interactive body have independent positions");
    require(station.left == 6 && station.right == 294 &&
            detail.host.scene.hit(7, middle) == &access && detail.host.scene.hit(293, middle) == &access &&
            !detail.host.scene.hit(5, middle) && !detail.host.scene.hit(295, middle),
            "both ends of a detail row share the six-DIP history inset and clickable width");
    const auto& more = detail.widget("network.more");
    const auto& connection = detail.widget("network.environment.access").rect;
    require(more.focusable && more.enabled && more.action && more.name == T("compact.history.moreActions") &&
            more.rect.right - more.rect.left >= 32 && more.rect.bottom - more.rect.top >= 32 &&
            more.rect.left >= connection.right + 6 && more.rect.top < connection.bottom && more.rect.bottom > connection.top &&
            more.rect.bottom <= detail.widget("network.environment.authorization").rect.top,
            "the connection menu shares the access row without overlapping its text or the next fact");
    enum class Choice { dismiss, decline, replace, hide, reopen, accept, absent };
    for (auto choice : {Choice::dismiss,Choice::decline,Choice::replace,Choice::hide,Choice::reopen,Choice::accept,Choice::absent}) {
        detail.ui.was_showing_details = true;
        int shown = 0, confirms = 0;
        test_revoke_menu(detail.context, [&](bool offered, bool forget) {
            ++shown;
            require(forget && offered == (choice != Choice::absent), "forget stays independent of this grant");
            return choice != Choice::dismiss;
        }, [&] {
            ++confirms;
            if (choice == Choice::replace) {
                app.revoke_trust();
                require(app.trust(), "a new grant can replace an old confirmation on the same connection");
            }
            if (choice == Choice::hide) detail.ui.was_showing_details = false;
            if (choice == Choice::reopen) ++detail.ui.confirmation_serial;
            return choice != Choice::decline;
        });
        require(shown == 1 && confirms == (choice == Choice::dismiss || choice == Choice::absent ? 0 : 1),
                "unavailable and dismissed choices never confirm");
        const auto state = app.snapshot();
        require(state.trusted == (choice != Choice::accept && choice != Choice::absent) &&
                state.mode == mode && state.remembered && app.current_network_record_id() == id &&
                !fake->evidence().fake_auth_submissions, "only current temporary permission changes");
    }
}

void pending_area_force_checks(View& parent) {
    stage = "detail confirmation with an area-only draft";
    auto services = std::make_unique<Services>(Scenario::daily);
    auto* fake = services.get();
    UiState* panel = nullptr;
    int confirmations = 0;
    AppController app(nullptr, RuntimeMode::normal, std::move(services), {},
        [&](HWND, const std::wstring&, const std::wstring&) {
            ++confirmations;
            panel->home_form_area = CampusArea::dormitory;
            return true;
        });
    app.start();
    app.connect();
    wifiruntime::wait_for([&] {
        app.on_changed();
        return fake->probes > 0 && !app.snapshot().busy && !app.worker_active() && !app.system_connectivity_running();
    });
    const auto original = app.snapshot();
    require(app.offline_smoke() && compact_can_force(app,original) && original.area != CampusArea::dormitory &&
        !original.unsaved_changes, "fake online report offers confirmed sign-in without an account edit");
    View detail(app, parent.host.window, parent.imaging, parent.output);
    panel = &detail.ui;
    panel->advanced_network = true;
    panel->detail_station = 1;
    detail.layout(300, 620);
    const auto retained = detail.widget("network.login").action;
    const auto draft = app.draft_revision();
    panel->begin_home_area(original);
    panel->home_form_area = CampusArea::dormitory;
    require(detail.context.pending_area(original) && !panel->auto_login_prompt, "only the panel area is pending after Escape");
    retained();
    require(confirmations == 0 && !app.snapshot().busy, "a retained force action rejects a newer area before showing confirmation");
    detail.layout(300, 620);
    require(!detail.host.scene.find("network.login"),"area-only drafts hide force login");
    panel->detail_station = 2;
    detail.layout(300,620);
    require(detail.widget("network.check").enabled, "an unsaved area keeps read-only checks available");
    panel->detail_station = 1;
    panel->home_form_area = original.area;
    detail.layout(300, 620);
    panel->begin_home_area(original);
    detail.widget("network.login").action();
    require(confirmations == 1 && detail.context.pending_area(app.snapshot()) && !app.snapshot().busy &&
        !app.worker_active() && app.draft_revision() == draft && app.snapshot().area == original.area &&
        !fake->evidence().fake_auth_submissions, "an area edited inside confirmation cannot authorize the old area");
    app.forget_all_networks();
    panel->detail_station = 0;
    detail.layout(300,620);
    for (const auto* id : {"network.remember","network.once"}) {
        detail.opened.clear();
        detail.widget(id).action();
        const auto after = app.snapshot();
        require(detail.opened == "reviewPanelArea" && detail.context.pending_area(after) && !after.trusted &&
            !after.remembered && !after.busy && !app.worker_active() && !fake->evidence().fake_auth_submissions,
            std::string(id) + " reviews the pending area before granting automatic access");
    }
    app.shutdown();
}

void pending_area_preflight_checks(AppController& app, const EngineSnapshot& original) {
    const auto draft = app.draft_revision();
    enum class Edit { before, menu, confirmation, decline };
    for (auto edit : {Edit::before,Edit::menu,Edit::confirmation,Edit::decline}) {
        UiState details, panel;
        details.was_showing_details = true;
        ViewContext ctx{app,details,nullptr,[] {},[](const std::string&) {},[] {},[](const std::string&) {},&panel};
        panel.begin_home_area(original);
        const auto change_area = [&] {
            panel.home_form_area = original.area == CampusArea::dormitory ? CampusArea::teaching : CampusArea::dormitory;
        };
        if (edit == Edit::before) change_area();
        int menus = 0, confirmations = 0;
        test_site_preflight_menu(ctx,[&](bool offered) {
            ++menus;
            require(offered == (edit != Edit::before), "the website login menu follows the panel area draft");
            if (edit == Edit::menu) change_area();
            return offered;
        },[&] {
            ++confirmations;
            if (edit == Edit::confirmation) change_area();
            return edit != Edit::decline;
        });
        const auto after = app.snapshot();
        require(menus == 1 && confirmations == (edit == Edit::before || edit == Edit::menu ? 0 : 1) &&
            ctx.pending_area(after) == (edit != Edit::decline) && !after.busy && !app.worker_active() &&
            after.area == original.area && after.checked_at == original.checked_at && draft == app.draft_revision(),
            "a stale website action or declined confirmation cannot queue a login");
    }
}

void compact_site_preflight_checks(AppController& app, EngineSnapshot snap) {
    stage = "explicit website preflight";
    const auto latest = app.internet_report();
    require(latest && compact_site_preflight(app,snap,*latest),
        "the current full website report supports a user-requested preflight");
    pending_area_preflight_checks(app,snap);
    auto site = InternetCheckReport{};
    site.base = *snap.last_report;
    site.selected_count = 1;
    site.websites.push_back({{"site-a","https://library.example/",true},{"timeout",0,8.0,WebsiteRecoverySignal::connectionFailure}});
    const auto offered = [&] { return compact_site_preflight(app,snap,site); };
    const auto valid = snap;
    const auto visible = compact_status(app,snap,status::present(status::input_from(snap)));
    require(offered() && !visible.offers("login") && !visible.offers("loginForm") && !compact_can_force(app,snap),
        "only the explicit website menu may offer a normal preflight for a site timeout");
    site.websites.front().result = {"forbidden",403,0.5};
    require(offered(), "an HTTP issue is eligible only for a user-requested preflight");
    site.websites.front().result = {"redirected",302,0.5,WebsiteRecoverySignal::campusRedirect};
    require(!offered(), "a campus redirect does not borrow the website-only action");
    site.websites.front().result = {"cancelled",0,0};
    require(!offered(), "an interrupted site check is not a failure");
    site.websites.front().result = {"timeout",0,8.0};
    site.websites_deferred = true;
    require(!offered(), "deferred site results do not enable preflight");
    site.websites_deferred = false;
    snap.last_report->campus_recovery_evidence = true;
    require(!offered(), "a physical campus hint belongs to its own action");
    snap = valid;
    snap.last_report->microsoft.state = EndpointState::timeout;
    require(!offered(), "a base failure never displays the website-only confirmation");
    snap = valid;
    snap.checked_at = AppController::wall_now() - 300;
    require(!offered(), "an expired menu observation cannot authorize a preflight");
    snap = valid;
    snap.unsaved_changes = true;
    require(!offered(), "an edited account cannot be substituted for the saved account");
    snap = valid;
    snap.submission_pending = true;
    require(!offered(), "a pending submission cannot be repeated from details");
    snap = valid;
    snap.paused = true;
    require(!offered(), "a user pause remains in force");
    snap = valid;
    snap.cooldown_remaining = 1;
    require(!offered(), "website errors do not override cooldown");
    snap = valid;
    snap.authentication_route.reset();
    require(!offered(), "no preflight without a bound route");
}

void history_toolbar_scroll_checks(View& view) {
    stage = "fixed history controls and independent list scrolling";
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    for (const float scale : {1.f, 2.f}) {
        view.canvas.set_text_scale(scale);
        for (const float span : {300.f, 660.f}) {
            ui.anchored = span == 300;
            for (const bool search : {false, true}) {
                ui.history_searching = search;
                view.layout(span, 720);
                const auto threshold = std::ceil(scene.compact_history_bar.minimum);
                require(threshold > scene.compact_fixed_header_min && threshold < 720 &&
                        scene.crosses_header_boundary(threshold - 1, threshold) &&
                        scene.crosses_header_boundary(threshold, threshold - 1) &&
                        !scene.crosses_header_boundary(threshold, threshold + 1),
                        "animation reflows only when crossing the measured toolbar breakpoint");
                for (const float height : {threshold - 1, threshold, threshold + 1, threshold - 1}) {
                    view.layout(span, height);
                    const bool pinned = height >= threshold;
                    const auto& bar = scene.compact_history_bar;
                    auto& pane = scene.layers.front();
                    const auto& control = view.widget(search ? "records.closeSearch" : "records.filter");
                    require(!view.widget("home.signal").scrolls && control.scrolls == !pinned &&
                            (bar.height > 0) == pinned && std::ceil(bar.minimum) == threshold &&
                            scene.right_pane.has_value() == (span == 660),
                            "only the toolbar changes at its breakpoint, in both directions");
                    if (scene.right_pane)
                        require(std::abs(scene.right_pane->viewport.top - (pane.viewport.top - bar.height)) < .1f,
                                "the detail pane always starts at the timeline");
                    if (!pinned) continue;
                    require(!ui.history_page.rows.empty(), "history scrolling fixture has records");
                    const auto& row = view.widget("records.row." + std::to_string(ui.history_page.rows.front()));
                    const auto r = control.rect;
                    pane.scroll = row.rect.top - r.top;
                    scene.clamp_scroll(0);
                    require(pane.scroll > 0 && row.scrolls && scene.visible_rect(row).top < pane.viewport.top &&
                            r.bottom <= pane.viewport.top && scene.visible_rect(control).top == r.top &&
                            scene.hit((r.left + r.right) / 2, (r.top + r.bottom) / 2) == &control,
                            "rows behind the fixed controls neither paint nor receive clicks there");
                    if (search) {
                        const auto offset = pane.scroll;
                        ui.home_focus = "records.search";
                        view.layout(span, height);
                        require(!view.widget("records.search").scrolls && scene.layers.front().scroll == offset,
                                "focusing a pinned search field does not rewind the results");
                    } else {
                        require(!view.widget("records.openSearch").scrolls && !view.widget("records.export").scrolls,
                                "the filter, search and export actions stay together");
                    }
                    view.geometry(span, height);
                }
            }
        }
    }
    ui.anchored = true;
    ui.history_searching = false;
}

void history_toolbar_checks(View& parent) {
    stage = "history pagination, filter and search feedback";
    View view(parent.context.app, parent.host.window, parent.imaging, parent.output);
    auto& ui = view.ui;
    ui.page = Page::records;
    ui.history_filter = HistoryFilter::samples;
    ui.history_offset = ui.history_limit = 32;
    view.layout(300,560);
    const auto& newer = view.widget("records.newer");
    require(newer.icon == "arrow-left" && newer.name == T("compact.history.newer"),
            "the return action uses the compact kit's left arrow");
    view.click("records.newer");
    require(!ui.history_offset && !ui.home_focus.empty(), "newer records restore the first page and target row");
    ui.home_focus.clear();
    history_toolbar_scroll_checks(view);

    ui.failures_only = true;
    const auto restriction = T("records.failuresOnly");
    for (const float scale : {1.f, 2.f}) {
        view.canvas.set_text_scale(scale);
        view.layout(300,560);
        const auto& button = view.widget("records.filter");
        const auto& search = view.widget("records.openSearch");
        require(button.name.find(restriction) != button.name.npos && button.rect.right <= search.rect.left &&
                (button.rect.bottom > search.rect.bottom) == (scale > 1),
                "only large text needs a second line for the active filter");
        if (scale > 1) {
            const auto& scene = view.host.scene;
            const auto r = scene.visible_rect(button);
            require(scene.hit(r.left+10,r.bottom-8) == &button &&
                    std::any_of(scene.widgets.begin(),scene.widgets.end(),[&](const Widget& item) {
                        return item.text == restriction && item.rect.bottom <= button.rect.bottom &&
                            view.canvas.measure(item.text,item.style,10000).width <= item.rect.right-item.rect.left;
                    }), "the full restriction remains readable and clickable");
        }
    }

    ui.history_searching = true;
    ui.records_copy_revision = view.context.app.diagnostics_export_revision();
    ui.records_feedback = "records.copyFailed";
    for (const float span : {300.f,660.f}) {
        ui.anchored = span == 300;
        view.layout(span,700);
        const auto& result = view.widget("records.feedback");
        require(view.host.scene.right_pane.has_value() == (span == 660) &&
                result.role == Role::status && result.text == T("records.copyFailed") && result.color == "warning" &&
                !result.right_pane && !result.scrolls && result.rect.top >= view.widget("records.search").rect.bottom &&
                result.rect.bottom <= view.host.scene.layers.front().viewport.top &&
                !view.host.scene.find("records.export"), "search keeps status below the field without a stale command");
    }
}

void compact_comparison_checks(View& view) {
    history_toolbar_checks(view);
    stage = "reported comparison scopes";
    auto& app = view.context.app;
    auto snap = app.snapshot();
    const auto layout = [&] { layout_network(view, snap); };
    const auto system = app.system_probe_display();
    require(system.stamp && system.report && snap.last_report, "comparison fixture supplies both observations");
    snap.checked_at = system.stamp;
    snap.last_report->mode = system.report->mode;
    layout();
    require(view.host.scene.find("network.comparison.common") && !view.host.scene.find("network.comparison.system.time") &&
        !view.host.scene.find("network.comparison.physical.time"), "matching displayed time and mode appear only once");
    require(view.host.scene.find("network.comparison.same") && !view.host.scene.find("network.comparison.physical.apple") &&
            view.widget("network.comparison.system.apple").name.find(T("env.physicalProbe")) != std::wstring::npos,
        "the matching single-link results are displayed once and announce both paths");
    const auto saved_scale = view.canvas.text_rendering_info().text_scale;
    for (const float scale : {1.f, 2.f}) {
        view.canvas.set_text_scale(scale);
        layout();
        const auto& widgets = view.host.scene.widgets;
        const auto label = std::find_if(widgets.begin(), widgets.end(), [](const Widget& w) { return w.text == L"Microsoft"; });
        const auto& result = view.widget("network.comparison.system.microsoft").rect;
        require(label != widgets.end() && label->rect.top == result.top && result.left >= label->rect.right + 10 &&
                view.widget("network.comparison.system.apple").rect.left == result.left,
                "the endpoint column retains its gutter and alignment at large type");
    }
    view.canvas.set_text_scale(saved_scale);
    snap.tunnel = true;
    layout();
    require(!view.host.scene.find("network.comparison.same") && view.host.scene.find("network.comparison.physical.apple"),
        "a tunnel preserves each observation even if rounded timings match");
    snap.tunnel = false;
    snap.last_report->microsoft.elapsed += .01;
    layout();
    require(!view.host.scene.find("network.comparison.same") &&
        view.widget("network.comparison.system.microsoft").text != view.widget("network.comparison.physical.microsoft").text,
        "successful observations with different durations cannot be folded");
    snap.last_report->microsoft.state = EndpointState::timeout;
    layout();
    require(view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.physical.microsoft").text == T("endpoint.timeout") &&
        view.widget("network.comparison.physical.microsoft").color == "warning" &&
        view.widget("network.comparison.system.microsoft").color == "textPrimary" &&
        view.widget("network.comparison.system.microsoft").text != T("endpoint.timeout"),
        "sharing time and scope keeps the two endpoint results independent");
    snap.last_report->microsoft = system.report->microsoft;
    snap.last_report->mode = system.report->mode == ProbeMode::quick ? ProbeMode::complete : ProbeMode::quick;
    layout();
    require(!view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.system.mode").text != view.widget("network.comparison.physical.mode").text,
        "different scopes retain both labels");
    snap.last_report->mode = system.report->mode;
    snap.checked_at = *system.stamp - 2;
    layout();
    require(!view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.system.time").text != view.widget("network.comparison.physical.time").text,
        "different observation times remain separate");

    stage = "independent comparison lifetimes";
    snap.checked_at = system.stamp;
    const auto finished = snap;
    const auto placeholder = [&](const char* key) {
        layout();
        return !view.host.scene.find("network.comparison.common") &&
            !view.host.scene.find("network.comparison.physical.mode") &&
            view.widget("network.comparison.physical.time").text == T(key) &&
            view.widget("network.comparison.physical.apple").text == T(key) &&
            view.widget("network.comparison.physical.microsoft").text == T(key) &&
            view.widget("network.comparison.system.time").text == win::widen(clock_seconds(*system.stamp)) &&
            view.widget("network.comparison.system.apple").text == L"67 ms" &&
            !view.host.scene.find("network.expired");
    };
    snap.busy = true;
    require(placeholder("dashboard.checking"), "a new check cannot carry the old completion time or scope");
    snap.verifying_campus = true;
    layout();
    require(view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.same").text == T("compact.station.same") &&
        view.widget("network.comparison.system.apple").text == L"67 ms",
        "a separate campus verification keeps completed public observations");
    snap = finished;
    snap.status = EngineStatus::cancelled;
    layout();
    require(app.internet_report() && view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.same").text == T("compact.station.same") &&
        view.widget("network.comparison.system.apple").text == L"67 ms",
        "cancelling a service-only verification does not cancel completed internet checks");
    snap = finished;
    snap.last_report->complete_result = CompleteCheckResult::cancelled;
    require(placeholder("endpoint.cancelled"), "a cancelled report does not lend its values or stamp to the other path");
    snap = finished;
    snap.checked_at.reset();
    require(placeholder("env.internet.notChecked"), "untimed results cannot borrow the system time");
    snap.checked_at = *system.stamp + 3600;
    require(placeholder("env.internet.notChecked"), "a future completion is not current evidence");
    snap.checked_at = system.stamp;
    snap.last_report.reset();
    require(placeholder("env.internet.notChecked"), "time alone never confirms a probe");
    snap = finished;
    snap.offer_forced_login = true;
    snap.mode = MonitoringMode::recover;
    snap.draft_complete = true;
    snap.unsaved_changes = false;
    layout();
    require(view.host.scene.find("network.login") != nullptr, "fresh eligible evidence offers explicit sign-in");
    view.ui.begin_home_area(snap);
    view.ui.home_form_area = snap.area == CampusArea::dormitory ? CampusArea::teaching : CampusArea::dormitory;
    layout();
    require(!view.host.scene.find("network.login") && view.widget("network.check").enabled,
        "an unsaved area alone blocks the detail login action without disabling read-only checks");
    view.ui.finish_home_area();
    view.ui.home_form_area = snap.area;
    pending_area_force_checks(view);
    trust_menu_checks(view);
    snap.checked_at = *system.stamp - 300;
    layout();
    require(!view.host.scene.find("network.login") && view.host.scene.find("network.expired") &&
        !view.host.scene.find("network.comparison.common") &&
        view.widget("network.comparison.physical.time").text == win::widen(clock_seconds(*snap.checked_at)) &&
        view.widget("network.comparison.physical.apple").text == T("compact.history.expired") &&
        view.widget("network.comparison.system.apple").text == L"67 ms",
        "a stale path keeps only its own timestamp and cannot offer sign-in or suppress the fresh path");
    snap = finished;
    snap.sleeping = true;
    layout();
    require(view.widget("network.comparison.physical.time").text == T("env.internet.notChecked") &&
        view.widget("network.comparison.system.time").text == T("env.internet.notChecked") &&
        !view.host.scene.find("network.comparison.common"), "a suspended connection exposes no current evidence");
    snap = finished;
    stage = "single wireless login target";
    const auto target = win::widen(app.authentication_target_name());
    require(app.network().access == "wifi" && !target.empty() && !snap.multiple_networks,
        "a single wireless fixture has a known login target");
    const auto with_toolbar = [&](bool truncate) {
        auto& scene = view.host.scene;
        view.ui.detail_station = 0;
        scene.widgets.clear();
        const auto presentation = status::present(status::input_from(snap));
        Builder toolbar(scene, view.canvas, 0, 0, 300, 0, false);
        build_compact_toolbar(toolbar, view.context, snap, presentation);
        if (truncate)
            for (auto& widget : scene.widgets)
                if (widget.id == "home.networkName") widget.compact = true;
        Builder panel(scene, view.canvas, 0, 16, 268, toolbar.y());
        build_compact_network(panel, view.context, snap, presentation);
    };
    snap.checked_at = system.stamp;
    snap.last_report = sample(ProbeMode::complete, true);
    with_toolbar(false);
    require(view.widget("home.networkName").text == target && !view.host.scene.find("network.environment.authenticationTarget"),
        "a fully visible login target needs no duplicate row on a single connection");
    with_toolbar(true);
    require(view.widget("network.environment.authenticationTarget").text == target,
        "a truncated subtitle cannot replace the full login target");
    snap.last_report->microsoft.state = EndpointState::timeout;
    snap.last_report->complete_result = CompleteCheckResult::partial;
    with_toolbar(false);
    require(view.widget("home.networkName").text == target &&
        view.widget("network.station.access").name.find(target) != std::wstring::npos,
        "one failed endpoint stays in details without replacing the current wireless network");
}

void compact_network_observations(View& view) {
    stage = "connection-scoped network details";
    auto& app = view.context.app;
    require(app.offline_smoke() && app.observing_network(), "isolated network observation");
    view.ui.home_presentation.reset();
    auto snap = app.snapshot();
    snap.mode = MonitoringMode::recover;
    snap.has_saved = snap.remembered = snap.network_available = true;
    snap.auto_login = AutoLoginState::ready;
    snap.last_attempt.emplace().outcome = Outcome::success;
    snap.last_discovery.emplace().teaching = Discovery::confirmed;
    snap.required_campus_verification = Discovery::confirmed;
    snap.current_attempt_at.reset();
    snap.current_verification_at.reset();
    const auto layout = [&] { layout_network(view, snap); };
    const auto text = [&](const char* id) { return view.widget(std::string("network.environment.") + id).text; };
    const auto saved_scale = view.canvas.text_rendering_info().text_scale;
    for (const float scale : {1.f, 1.5f, 2.f}) {
        view.canvas.set_text_scale(scale);
        layout();
        const auto& widgets = view.host.scene.widgets;
        const auto label = std::find_if(widgets.begin(),widgets.end(),[](const Widget& w) {
            return w.text == T("compact.history.lastLogin");
        });
        const auto& value = view.widget("network.environment.lastLogin").rect;
        require(label != widgets.end() && label->rect.top == value.top && value.left >= label->rect.right + 15,
                "large network detail labels stay separated from short values on the same row");
    }
    view.canvas.set_text_scale(saved_scale);
    layout();
    require(text("lastLogin") == T("compact.history.noLogin") &&
        text("campusService") == T("compact.station.unconfirmed"),
        "previous observations are not attributed to a new connection");
    const auto now = AppController::wall_now();
    snap.current_attempt_at = now - 180;
    layout();
    require(text("lastLogin").ends_with(T("compact.history.loginSuccess")) &&
        text("campusService") == T("compact.station.unconfirmed"),
        "a login does not stand in for a service observation");
    snap.current_verification_at = now - 60;
    snap.current_attempt_at = now + 600;
    layout();
    require(text("lastLogin") == T("compact.history.noLogin") &&
        text("campusService").ends_with(T("compact.station.confirmed")),
        "a service observation never supplies a missing or future login time");
    snap.current_attempt_at = now - 180;
    snap.last_attempt->outcome = Outcome::uncertain;
    snap.last_attempt->credential_submission_started = true;
    snap.required_campus_verification = Discovery::unconfirmed;
    snap.last_discovery->issue = CampusVerificationIssue::dnsTls;
    snap.auto_login = AutoLoginState::awaitingProof;
    layout();
    require(text("lastLogin").ends_with(T("compact.history.loginUnknown")) &&
        view.widget("network.environment.lastLogin").color == "warning" &&
        text("campusService").ends_with(T("endpoint.tls")) && text("authorization") == T("auto.awaitingProof.chip"),
        "waiting for fresh evidence is distinct from an active authorization");
    snap.last_attempt->outcome = Outcome::cancelled;
    snap.last_attempt->credential_submission_started = false;
    snap.auto_login = AutoLoginState::needsTrust;
    layout();
    require(text("lastLogin").ends_with(T("compact.history.unsent")) &&
        view.widget("network.environment.lastLogin").color == "textPrimary" &&
        text("authorization") == T("compact.history.waiting"), "an unsent request never confirms network trust");
    snap.auto_login = AutoLoginState::ready;
    snap.multiple_networks = true;
    snap.authentication_route.reset();
    layout();
    require(text("authorization") == T("compact.history.waiting"), "no inferred target on ambiguous links");
    snap.multiple_networks = false;
    snap.needs_selection = true;
    layout();
    require(text("authorization") == T("compact.state.area"), "pending selection overrides old network memory");
    snap.status = EngineStatus::online;
    snap.checked_at = now;
    snap.last_report = ConnectivityReport::simple(true,true);
    const auto station = [&] { return view.widget("network.station.internet").name; };
    layout();
    require(station().find(T("env.physicalProbe") + L" " + T("endpoint.successTitle")) != std::wstring::npos &&
        view.widget("network.comparison.system.apple").text == T("env.internet.notChecked") &&
        view.widget("network.comparison.physical.apple").text == T("endpoint.successTitle") &&
        view.widget("network.comparison.physical.microsoft").text == T("endpoint.successTitle"),
        "a direct-only observation names its path and does not invent zero latency");
    snap.last_report->microsoft.elapsed = .00025;
    layout();
    require(station().find(T("env.physicalProbe") + L" <1 ms") != std::wstring::npos &&
        view.widget("network.comparison.physical.microsoft").text == L"<1 ms",
        "a measured submillisecond success takes precedence over an untimed success");
    snap.checked_at = now - 301;
    layout();
    require(station().find(T("env.physicalProbe")) == std::wstring::npos &&
        view.widget("network.comparison.physical.apple").text == T("compact.history.expired"),
        "a direct-only observation cannot outlive its validity");
    snap.status = EngineStatus::cancelled;
    snap.checked_at = now;
    snap.last_report = sample(ProbeMode::quick,true);
    layout();
    require(station().find(T("env.physicalProbe")) == std::wstring::npos &&
        !app.internet_report() && !view.host.scene.find("network.comparison.physical.mode") &&
        view.widget("network.comparison.physical.time").text == T("endpoint.cancelled") &&
        view.widget("network.comparison.physical.apple").text == T("endpoint.cancelled") &&
        view.widget("network.comparison.physical.apple").color == "textSecondary" &&
        view.widget("network.comparison.system.time").text == T("env.internet.notChecked"),
        "cancelling a physical check does not resurrect an older engine report or change the system path");
}

void compact_history_pixels(View& view) {
    stage = "timeline transparent gaps";
    Canvas canvas;
    ComPtr<IWICBitmap> bitmap;
    checked(view.imaging->CreateBitmap(600,88,GUID_WICPixelFormat32bppPBGRA,WICBitmapCacheOnLoad,&bitmap),
        "transparent history surface");
    require(canvas.init() && canvas.attach_bitmap(view.host.window,192,bitmap.Get()), "transparent history target");
    auto history = std::make_shared<motion::Timeline>();
    history->gaps = {{1,.25,.25},{2,.5,.75}};
    motion::LineInput input;
    input.position = motion::Position::connected;
    input.tone = motion::Tone::normal;
    input.width = 300;
    input.history = history;
    input.selected = 1;
    const auto draw = [&] {
        require(canvas.begin(),"begin timeline");
        canvas.clear(D2D1::ColorF(0.f,0.f,0.f,0.f));
        canvas.signal(input,D2D1::RectF(0,0,300,44),make_palette(false,false));
        require(canvas.end(),"render timeline");
    };
    const auto alpha = [&](int x, int y = 20) {
        WICRect rect{x*2,y*2,1,1};
        std::array<BYTE,4> pixel{};
        checked(bitmap->CopyPixels(&rect,4,4,pixel.data()),"history pixel");
        return pixel[3];
    };
    // 按时间轴的实际起点和长度取点，边距再变也不用改这里
    const auto at = [&](double fraction) {
        return static_cast<int>(design::size::history_left + fraction * (input.width - design::size::history_spare));
    };
    const int point = at(.25), from = at(.5), middle = at(.625), to = at(.75);
    draw();
    require(alpha(point - 6) && !alpha(point - 2) && alpha(point) && !alpha(point + 2) && alpha(point + 6) &&
        alpha(point,15) && !alpha(middle + 1,15), "only the selected marker grows in a transparent single-point gap");
    require(alpha(from - 6) && !alpha(from) && !alpha(from + 8) && alpha(middle) && !alpha(to) && alpha(to + 5),
        "an extended outage removes the entire interval without painting a background");
    input.position = motion::Position::network;
    input.tone = motion::Tone::inactive;
    input.lift = .5;
    draw();
    require(!alpha(189,33) && !alpha(34,22) && alpha(point,15) && !alpha(274,20),
        "an unchecked live network leaves no floating tip or station on the selected timeline");
    input.history = std::make_shared<motion::Timeline>();
    input.selected.reset();
    draw();
    require(alpha(220) && !alpha(189,33) && !alpha(34,22), "an empty timeline still draws an uninterrupted axis");
    input.history.reset();
    draw();
    require(!alpha(220) && alpha(189,33) && alpha(34,22), "leaving history restores the live loose tip and station");
    input.position = motion::Position::connected;
    input.tone = motion::Tone::normal;
    draw();
    require(alpha(point - 2) && alpha(point + 2) && alpha(from + 8) && !alpha(point,15), "returning to live clears the old cuts and warning");
}

void detail_motion_checks() {
    stage = "network disclosure motion and reversal";
    StationMotion rows;
    const StationMotion::Tops wifi{100,240,270,300}, campus{100,130,370,400}, internet{100,130,160,460};
    rows.layout(wifi,0,0,1,true);
    rows.layout(campus,1,0,2,true);
    auto header = [&] {
        WidgetLook look;
        rows.follow("station.row.1",160,look,true);
        return look;
    };
    require(header().dy == 110 && header().on == 0 && rows.sample(2.10,0,true),
        "switch begins at the previous row without a jump");
    const auto mid = header();
    require(mid.dy > 0 && mid.dy < 110 && mid.on > 0 && mid.on < 1,
        "the header and chevron travel together");
    WidgetLook early, late;
    rows.follow("station.body.1",185,early);
    rows.follow("station.body.1",360,late);
    require(early.alpha > 0 && early.alpha < 1 && early.dy == mid.dy && late.alpha == 0,
        "only facts that fit above the next moving header can appear");
    rows.layout(wifi,0,12,2.10,true);
    require(std::abs(240 + header().dy - 12 - (130 + mid.dy)) < .001f && header().on == mid.on,
        "reversing preserves painted position and angle across scroll changes");
    rows.layout(internet,2,12,2.11,true);
    require(rows.sample(2.17,12,true) && !rows.sample(2.50,12,true) && header().dy == 0 && header().on == 0,
        "a third destination settles with no idle frames");
    rows.layout(campus,1,0,3,true);
    require(!rows.sample(3.02,0,false) && header().dy == 0 && header().on == 1,
        "reduced motion goes straight to the current station");
    SignalMotion signal;
    motion::LineInput line;
    line.details = true;
    line.station = 0;
    signal.update(line,true,false,1);
    line.station = 1;
    require(signal.update(line,true,false,2) && signal.step(2.06),
        "station change alone drives a signal frame");
    const auto weights = signal.emphasis_for_testing();
    require(weights[0] > 0 && weights[1] > 0 && std::abs(weights[0] + weights[1] - 1) < .001,
        "the two live dots exchange emphasis gradually");
    line.station = 0;
    signal.update(line,true,false,2.06);
    require(signal.emphasis_for_testing() == weights && !signal.update(line,false,false,2.07) && !signal.active(),
        "reversing a dot is continuous and hiding stops its clock");
    require(!signal.update(line,true,true,3) && signal.emphasis_for_testing()[0] == 1,
        "reopening with motion disabled keeps the exact selected radius");
}

void compact_history_checks(View& view, Services& services) {
    auto& ui = view.ui;
    detail_motion_checks();
    compact_history_pixels(view);
    stage = "timeline preview and selection agree";
    {
        motion::LineInput input;
        configure_history_line(view.context,input);
        const auto& shown = input.history;
        require(shown && shown->samples.size() == 8 && shown->gaps.size() == 3, "timeline interaction fixture");
        for (const double span : {300.,680.}) {
            const auto x = [&](std::size_t index) { return 6 + shown->samples[index] * (span - 44); };
            input.width = span;
            const auto full = history_cuts(input,1);
            const auto half = history_cuts(input,.5);
            require(history_cuts(input,0).empty() && full.size() == 2 && half.size() == 2 &&
                std::abs(full[0].first - (x(0)-3)) < .01 && std::abs(full[0].last - (x(3)+3)) < .01 &&
                std::abs(full[1].first - (x(4)-3.5)) < .01 && std::abs(full[1].last - (x(6)+3.5)) < .01 &&
                std::abs(2 * (half[0].last-half[0].first) - (full[0].last-full[0].first)) < .01,
                "gaps grow with the reveal and adjacent cuts merge without moving either marker");
            const auto matches = [&](double location, std::size_t point, std::size_t gap) {
                const auto preview = history_preview(ui,*shown,location,span);
                return preview.sample == point && preview.gap == shown->gaps[gap].id &&
                    released_history_gap(shown,shown,preview.gap,true,location,span) == shown->gaps[gap].id;
            };
            require(matches(x(1),0,0) && matches(x(3),3,0),
                "cancelled checks inside an incident never replace a failure preview");
            const auto midpoint = (x(0) + x(3)) / 2;
            require(matches(midpoint - .25,0,0) && matches(midpoint + .25,3,0),
                "a single incident switches previews at the midpoint of its drawn failure markers");
            require(matches(x(4),4,1) && matches(x(5),6,2) && matches(x(6)+11.9,6,2),
                "overlap, equal-time successes and the expanded target all preview the selected incident");
            require(!shown->hit(x(6)+12.1,span) &&
                history_preview(ui,*shown,x(6)+12.1,span).sample == shown->nearest(x(6)+12.1,span) &&
                history_preview(ui,*shown,x(7),span).sample == 7, "outside the warning target the nearest sample remains available");
            const auto gesture = [&](double down, std::optional<double> move, double up) {
                const auto inside = [span](double px) { return px >= 0 && px < span; };
                auto preview = history_preview(ui,*shown,down,span);
                if (move) preview = inside(*move) ? history_preview(ui,*shown,*move,span) : HistoryPreview{};
                return released_history_gap(shown,shown,preview.gap,inside(up),up,span);
            };
            const double a = x(1), b = x(4);
            require(gesture(a,{},a) == shown->gaps[0].id, "click opens the previewed warning");
            require(!gesture(a,{},b), "a coalesced final move cannot open an unseen warning");
            require(gesture(a,b,b) == shown->gaps[1].id, "dragging onto the next warning previews and opens it");
            require(!gesture(a,b,a), "the initial warning is stale after another preview");
            require(!gesture(a,b,span+10) && !gesture(a,-1,b), "leaving the timeline cancels the preview");
            require(gesture(a,{},x(3)) == shown->gaps[0].id, "different samples of one warning keep its target");
            require(!gesture(a,x(6)+12.1,x(6)), "a nearest sample cannot stand in for a warning hit");
        }
        const auto replaced = std::make_shared<motion::Timeline>(*shown);
        require(!history_preview(ui,*replaced,6,300).sample && !released_history_gap(shown,replaced,shown->gaps[0].id,true,6,300),
            "a replaced timeline cannot preview or select the prior incident");
        const auto x = 6 + shown->samples[6] * 260;
        const auto hit = history_preview(ui,*shown,x,300);
        const auto outside = history_preview(ui,*shown,x + 12.1,300);
        const auto nearby = F("compact.history.nearby",{{"count","2"}});
        ui.history_selection = shown->gaps.front().id;
        motion::LineInput preview;
        configure_history_line(view.context,preview);
        require(preview.selected == ui.history_selection && hit.gap == shown->gaps.back().id &&
            outside.sample == hit.sample && !outside.gap, "a nearby sample can be outside the clickable warning");
        require(ui.set_history_hover(hit.sample,hit.gap), "the warning becomes active");
        view.render("timeline-nearby-300",300,0);
        const auto& line = view.host.scene.signal_input;
        require(line && line->selected == hit.gap && line->marker == shown->samples[6] &&
            ui.history_selection == shown->gaps.front().id && view.widget("home.networkName").text.find(nearby) != std::wstring::npos,
            "the newly previewed warning takes precedence without changing the selected row");
        const auto shows = [&](std::string_view key) {
            return std::any_of(view.host.scene.widgets.begin(), view.host.scene.widgets.end(),
                [&](const Widget& item) { return item.text == T(key); });
        };
        require(shows("compact.history.noAccessMode") && shows("compact.history.split") && !shows("compact.history.noRecovery") &&
            !shows("compact.history.retry") && !shows("compact.history.recovered") && !shows("records.sampleResult.quick"),
            "a 600-second split must not deny later passing checks or attach another incident's outcome");
        require(ui.set_history_hover(outside.sample,outside.gap) &&
            configure_history_line(view.context,preview).find(nearby) == std::wstring::npos && !preview.selected &&
            !released_history_gap(shown,shown,ui.history_hover_gap,true,x,300),
            "moving off the target clears its highlight, count and click even when nearest stays unchanged");
        ui.set_history_hover();
        configure_history_line(view.context,preview);
        require(preview.selected == ui.history_selection && !preview.marker, "leaving restores the prior row highlight");
        ui.history_selection = shown->gaps.back().id;
        view.render("timeline-basic-followup-300",300,0);
        const auto site_result = F("compact.history.sites", {{"passed","1"},{"total","2"}});
        require(std::any_of(view.host.scene.widgets.begin(), view.host.scene.widgets.end(), [&](const Widget& item) {
            return item.text == site_result && item.rect.bottom - item.rect.top <=
                std::ceil(view.canvas.line_height(TextStyle::caption)) + 1;
        }), "the complete website count fits a separate line in the compact incident view");
        require(shows("records.sampleResult.quick") && !shows("compact.history.recovered") &&
            !shows("compact.history.split") && !shows("compact.history.noRecovery") && !shows("compact.history.retry"),
            "a quick check after a website failure only confirms the base check");
        ui.history_filter = HistoryFilter::samples;
        const auto& samples = view.context.app.health().items();
        const auto site = std::find_if(samples.begin(), samples.end(), [](const auto& entry) { return entry.site_total == 2; });
        require(site != samples.end() && site - samples.begin() >= 3, "partial and passing samples precede the website failure");
        require(site + 1 != samples.end() &&
            view.widget("records.row." + std::to_string(site->transient_id)).name.find(
                F("compact.history.until",{{"time",clock_text((site+1)->time)}})) == std::wstring::npos,
            "a later quick check does not establish when a website failure ended");
        const auto same_minute = F("compact.history.until",{{"time",clock_text((site-1)->time)}});
        require(clock_text((site-2)->time) == clock_text((site-1)->time) &&
            view.widget("records.row." + std::to_string((site-2)->transient_id)).name.find(same_minute) == std::wstring::npos,
            "an incident that ends in its first minute has no duplicate end label");
        ui.history_selection = (site-3)->transient_id;
        configure_history_line(view.context,preview);
        require(preview.selected == shown->gaps.front().id, "a later failure selects its own incident");
        ui.history_selection = (site-1)->transient_id;
        configure_history_line(view.context,preview);
        require(!preview.selected, "a passing sample must not dim every warning");
        ui.history_selection.reset();
        ui.history_filter = HistoryFilter::incidents;
    }
    stage = "history filter transitions";
    const auto layout = [&] { view.layout(300, 520); };
    const auto count = [&] {
        const auto& rows = view.host.scene.widgets;
        return std::count_if(rows.begin(), rows.end(), [](const Widget& w) { return w.id.starts_with("records.row."); });
    };
    ui.history_filter = HistoryFilter::samples;
    ui.history_searching = true;
    ui.search.clear();
    layout();
    const auto& search = view.widget("records.search");
    const auto& close = view.widget("records.closeSearch");
    require(search.compact && search.rect.top == close.rect.top && search.rect.bottom == close.rect.bottom &&
        search.rect.right + 6 == close.rect.left && close.rect.right == 300 - 10 &&
        search.rect.bottom - search.rect.top >= 32 && !view.host.scene.find("records.export"),
        "search and close share the same compact row without an old export action");
    const auto first = ui.history_revision;
    require(count() == 8, "no other filter is implied by opening search");
    ui.history_hover = 1;
    layout();
    require(first == ui.history_revision, "hover does not invalidate unchanged row commands");
    ui.history_hover.reset();
    ui.search = L"  mICROsoft  ";
    layout();
    require(first == ui.history_revision && count() == 8, "case folding and whitespace preserve the same page");
    ui.search = L"Microsoft " + T("endpoint.timeout");
    layout();
    require(first != ui.history_revision && count() == 3, "search matches recorded endpoint values");
    const auto by_value = ui.history_revision;
    ui.search = L"no-history-fixture-match";
    layout();
    require(by_value != ui.history_revision && !count() &&
        view.widget("records.empty").text == T("records.noMatch.title"), "no match differs from empty history");
    const auto& empty = view.widget("records.empty");
    require(empty.center && empty.rect.top >= view.widget("records.search").rect.bottom + 18 &&
            empty.rect.left + empty.rect.right == 300,
            "empty results sit centered below the search field, outside the row hit area");
    ui.search.clear();
    ui.failures_only = true;
    layout();
    require(count() == 4, "failure filter includes partial results and excludes cancellations, missing probes and success");
    const auto filtered = ui.history_revision;
    ui.history_filter = HistoryFilter::incidents;
    layout();
    require(filtered != ui.history_revision && count() == 3, "switch to incident groups invalidates the previous page");
    ui.failures_only = false;
    require(close_history_layer(ui) && ui.search.empty() && !ui.history_searching, "Escape restores the list");
    layout();
    const auto& history = view.context.app.health().items();
    const auto latest = std::find_if(history.rbegin(), history.rend(), [](const auto& entry) { return entry.site_total == 2; });
    require(latest != history.rend(), "site failure fixture");
    ui.search = win::widen(clock_seconds(latest->time));
    ui.history_searching = true;
    ui.history_filter = HistoryFilter::samples;
    layout();
    require(count() == 2, "same-second samples retain distinct records in timestamp searches");
    const auto key = "records.row." + std::to_string(latest->transient_id);
    view.click(key);
    layout();
    require(ui.history_selection == latest->transient_id && view.host.scene.signal_input &&
        view.host.scene.signal_input->selected == latest->transient_id,
        "second sample with identical timestamp opens its own values and warning");
    stage = "selected search result across detach and both sides of the split threshold";
    const bool anchored = ui.anchored;
    const auto text_scale = view.canvas.text_rendering_info().text_scale;
    const auto revision = ui.history_revision;
    for (const float scale : {1.f, 1.5f}) {
        view.canvas.set_text_scale(scale);
        for (const float span : {360.f, 659.f, 660.f, 780.f, 660.f, 659.f, 360.f}) {
            ui.anchored = span == 360;
            view.layout(span, 520);
            const auto& scene = view.host.scene;
            const auto& row = view.widget(key);
            const auto edge = scene.layers.front().viewport.right;
            require(scene.right_pane.has_value() == (span >= 660) &&
                    row.rect.left == 6 && row.rect.right == edge - 6 &&
                    view.widget("records.closeSearch").rect.right == edge - 10 &&
                    view.widget("home.signal").rect.right == span,
                    "list, search toolbar and full-width timeline retain their insets");
            require(row.checked && !row.right_pane && ui.history_revision == revision &&
                    scene.signal_input && scene.signal_input->selected == latest->transient_id,
                    "changing panes retains the selected sample and corresponding timeline warning");
            if (scene.right_pane) {
                const auto& station = view.widget("network.station.access");
                require(edge == (span == 660 ? 349.f : 412.f) && station.right_pane &&
                        station.rect.left == edge + 1 + 6 && station.rect.right == span - 6,
                        "the right column clears the divider and mirrors the list's row margins");
            }
            view.geometry(span, 520);
        }
    }
    view.canvas.set_text_scale(text_scale);
    ui.anchored = anchored;
    ui.search = T("status.cancelled.headline");
    layout();
    require(!ui.history_selection && count() == 1 && view.host.scene.signal_input &&
        !view.host.scene.signal_input->selected, "the first filtered frame clears both selection and warning");
    close_history_layer(ui);
    compact_network_observations(view);
    require(!services.probes && !services.system_probes, "filter and timestamp interactions are passive");
}

double fixture_midnight() {
    static const auto boundary = [] {
        const auto stamp = static_cast<std::time_t>(AppController::wall_now());
        std::tm tomorrow{};
        require(localtime_s(&tomorrow, &stamp) == 0, "fixture local date");
        ++tomorrow.tm_mday;
        tomorrow.tm_hour = tomorrow.tm_min = tomorrow.tm_sec = 0;
        tomorrow.tm_isdst = -1;
        const auto result = std::mktime(&tomorrow);
        require(result > stamp, "next local day");
        return static_cast<double>(result);
    }();
    return boundary;
}

records::HealthLog midnight_fixture() {
    const auto start = fixture_midnight();
    records::HealthLog samples;
    samples.append(records::sample_from(sample(ProbeMode::quick, false), start - 60));
    samples.append(records::sample_from(sample(ProbeMode::quick, false), start + 60));
    samples.append(records::sample_from(sample(ProbeMode::complete, true), start + 120, 2, 2));
    return samples;
}

records::EventLog midnight_events() {
    const auto start = fixture_midnight();
    records::EventLog events;
    events.append(start + 30, std::string(copy::text("event.succeededTeaching")));
    events.append(start + 31, std::string(copy::text("event.succeededDormitory")));
    events.append(start + 32, std::string(copy::text("event.online")));
    events.append(start + 60, "fixture first");
    events.append(start + 60, "fixture second", true);
    return events;
}

void compact_history_midnight(View& view) {
    stage = "local midnight history";
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    ui.page = Page::records;
    ui.history_filter = HistoryFilter::samples;
    const auto layout = [&](double offset) {
        scene.widgets.clear();
        Builder panel(scene, view.canvas, 0, 16, 268, 0);
        build_compact_history(panel, view.context, fixture_midnight() + offset);
    };
    const auto heading = [&](std::string_view key) {
        return std::any_of(scene.widgets.begin(), scene.widgets.end(), [&](const Widget& item) {
            return item.role == Role::heading && item.text == T(key);
        });
    };
    const auto count = [&] {
        return std::count_if(scene.widgets.begin(), scene.widgets.end(), [](const Widget& w) {
            return w.id.starts_with("records.row.");
        });
    };
    layout(-1);
    require(next_history_change(ui, fixture_midnight() - 1) == fixture_midnight(),
        "an open history refreshes its day labels at local midnight without polling");
    layout(0);
    require(next_history_change(ui, fixture_midnight()) == fixture_midnight() + 60,
        "the first future sample becomes eligible without a new network callback");
    layout(-1);
    require(count() == 1 && heading("compact.history.today") && !heading("compact.history.yesterday"),
        "the two observations after midnight remain in the future");
    layout(180);
    require(count() == 3 && heading("compact.history.today") && heading("compact.history.yesterday"),
        "crossing local midnight relabels observations and admits newly elapsed samples");
    ui.history_filter = HistoryFilter::incidents;
    ui.history_selection = view.context.app.health().items().front().transient_id;
    const auto shows = [&](std::string_view key) {
        return std::any_of(scene.widgets.begin(), scene.widgets.end(),
            [&](const Widget& item) { return item.text == T(key); });
    };
    layout(119);
    const auto recovery = F("compact.history.until",{{"time",clock_text(fixture_midnight()+120)}});
    const auto selected = "records.row." + std::to_string(*ui.history_selection);
    require(view.widget(selected).name.find(recovery) == std::wstring::npos,
        "before the passing sample arrives there is no end time");
    require(shows("compact.history.noRecovery") && shows("compact.history.retry") &&
        !shows("compact.history.split") && !shows("compact.history.recovered"),
        "a future passing sample does not close the most recent group");
    layout(180);
    require(count() == 1, "a date change alone never splits a continuous outage");
    require(view.widget(selected).name.find(recovery) != std::wstring::npos,
        "a cross-midnight incident ends at the observed recovery time");
    require(shows("compact.history.recovered") && !shows("compact.history.retry") &&
        !shows("compact.history.noRecovery") && !shows("records.sampleResult.quick"),
        "a completed full round replaces the pending group message once its timestamp is reached");
    ui.history_selection.reset();
    layout(86400 + 60);
    require(next_history_change(ui, fixture_midnight() + 86400 + 60) == fixture_midnight() + 86400 + 120,
        "the next expiry advances to the surviving sample");
    require(!count() && view.widget("records.empty").text == T("compact.history.noIncidents"),
        "an exact 24-hour-old failure expires without removing the later passing sample");
    layout(86400 + 120);
    require(!count() && view.widget("records.empty").text == T("records.empty.title"), "the final observation also expires");
    ui.history_filter = HistoryFilter::events;
    ui.history_searching = true;
    ui.search = T("compact.history.loginSuccess");
    layout(180);
    require(count() == 2, "both portal responses say accepted without claiming connectivity");
    ui.search = T("compact.history.baseReachable");
    layout(180);
    require(count() == 1, "the basic connectivity event stays distinct from accepted logins");
    ui.search = L"FIXTURE";
    layout(180);
    require(count() == 2, "action search includes distinct events with the same time");
    ui.failures_only = true;
    layout(180);
    require(count() == 1 && std::any_of(scene.widgets.begin(), scene.widgets.end(), [](const Widget& item) {
        return item.id.starts_with("records.row.") && item.name.find(L"fixture second") != std::wstring::npos;
    }), "the failure-only action filter uses the recorded failure class");
}
