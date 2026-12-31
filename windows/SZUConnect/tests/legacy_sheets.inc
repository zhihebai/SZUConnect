// Included by views_sheets.cpp inside szu::app, only for the original layout tests.
// Reuse the current snapshot checks, command handlers and confirmation bodies.

namespace {

std::wstring probe_result(const EndpointResult* result) {
    if (!result) return T("compat.result.notRun");
    if (result->succeeded()) {
        const double elapsed = std::isfinite(result->elapsed) ? std::clamp(result->elapsed, 0.0, 120.0) : 0;
        return F("endpoint.success", {{"ms", std::to_string(static_cast<long>(std::lround(elapsed * 1000)))}});
    }
    return T("endpoint." + std::string(to_string(result->state)));
}

void close_button(Builder& b, ViewContext& ctx) {
    b.gap(24);
    b.buttons({{"sheet.close", T("action.close"), ButtonStyle::secondary, [&ctx] { ctx.close(); }, "x"}});
}

}  // namespace

void build_home_section_header(Builder& b, ViewContext& ctx, const std::string& id, const std::string& icon,
    const std::wstring& title, const std::string& info_topic, bool expanded, bool collapsible,
    std::function<void()> toggle, const std::wstring& summary) {
    const float top = b.y();
    const float title_left = b.left() + 18 + 8;
    const float title_width = std::min(std::ceil(b.measure_text(title, TextStyle::headline, 10000).width) + 1,
        std::max(40.0f, b.width() - 18 - 8 - tokens::kSizeMinTarget + tokens::kSpaceXxs));
    const float info_left = std::min(b.left() + b.width() - tokens::kSizeMinTarget,
        title_left + title_width - tokens::kSpaceXxs);
    const float line = std::max(tokens::kSizeWindowsSectionTitleVisualHeight,
        b.measure_text(title, TextStyle::headline, title_width).height);
    if (collapsible) {
        Widget target; target.kind = Kind::panel; target.radius = 8;
        target.rect = D2D1::RectF(b.left(), top + (line - tokens::kSizeMinTarget) / 2,
            info_left, top + (line + tokens::kSizeMinTarget) / 2);
        target.id = id + ".disclosure"; target.name = title + L"，" + T(expanded ? "disclosure.expanded" : "disclosure.collapsed");
        target.role = Role::button; target.focusable = true; target.checked = expanded; target.action = std::move(toggle);
        b.add(std::move(target));
    }
    b.title_row(id, collapsible ? (expanded ? "chevron-down" : "chevron-right") : icon,
        title, TextStyle::headline, "textPrimary", info_label(info_topic),
        [&ctx, info_topic] { ctx.open("info:" + info_topic); }, {}, {}, {}, true);
    if (!summary.empty()) {
        b.gap(tokens::kSpaceS);
        b.text(summary, TextStyle::caption, "textSecondary", Role::text, id + ".summary");
    }
}

void build_inline_account(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    const bool collapsible = snap.has_saved && !snap.unsaved_changes;
    const bool expanded = ctx.ui.account_expanded || !collapsible;
    if (!expanded) ctx.ui.show_password = false;
    build_home_section_header(b, ctx, "home.account", "user", T("account.title"), "account", expanded, collapsible,
        [&ctx] { ctx.ui.account_expanded = !ctx.ui.account_expanded; ctx.ui.show_password = false; ctx.refresh(); },
        expanded ? std::wstring() : F("account.saved", {{"account", snap.saved_account_hint}}));
    if (!expanded) return;
    b.gap(tokens::kSpaceS);
    b.columns({
        [](Builder& col) { col.field("account.account", T("account.accountLabel"), L"", false, false); },
        [&ctx](Builder& col) {
            col.row({[&ctx](Builder& field) { field.field("account.password", T("account.passwordLabel"), L"", !ctx.ui.show_password, false); },
                     [&ctx](Builder& eye) { eye.icon_button("account.show", T(ctx.ui.show_password ? "action.hidePassword" : "action.showPassword"),
                         ctx.ui.show_password ? "eye-off" : "eye", [&ctx] { ctx.ui.show_password = !ctx.ui.show_password; ctx.refresh(); },
                         true, eye.field_height()); }},
                {0, tokens::kSizeMinTarget}, tokens::kSpaceXs, 128);
        }
    }, 150, tokens::kSpaceS);
    b.gap(tokens::kSpaceM);

    // Area selection and draft state share one responsive row.
    const auto account_state = F(snap.unsaved_changes ? "account.unsaved" : snap.has_saved ? "account.saved" : "account.notSaved",
        {{"store", U("app.store")}, {"account", snap.saved_account_hint}});
    const auto area_value = T("area." + std::string(to_string(snap.area)) + ".title");
    const float area_label_width = std::ceil(b.measure_text(T("account.areaTitle"), TextStyle::callout, 10000).width);
    const float area_picker_width = std::max(124.0f, std::ceil(b.measure_text(area_value, TextStyle::callout, 10000).width) + 30);
    const float area_height = std::max(tokens::kSizeMinTarget, b.measure_text(area_value, TextStyle::callout, area_picker_width - 30).height + 12);
    const float area_width = area_label_width + area_picker_width + tokens::kSizeMinTarget + tokens::kSpaceS * 2;
    std::vector<ButtonSpec> draft_actions;
    if (snap.unsaved_changes) {
        draft_actions.push_back({"account.discard", T("action.discard"), ButtonStyle::plain, [&ctx] {
            ctx.app.discard_draft(); ctx.ui.reload_account_inputs = true; ctx.ui.account_feedback.clear(); ctx.refresh();
        }, "", !ctx.app.read_only()});
        draft_actions.push_back({"account.save", T("action.saveAccount"), ButtonStyle::secondary, [&ctx] {
            switch (ctx.app.save_account()) {
                case ConnectionEngine::SaveResult::saved:
                case ConnectionEngine::SaveResult::unchanged: ctx.ui.account_feedback = "account.savedDone"; break;
                case ConnectionEngine::SaveResult::invalid: ctx.ui.account_feedback = "account.invalid"; break;
                case ConnectionEngine::SaveResult::failed: ctx.ui.account_feedback = "account.saveFailed"; break;
            }
            ctx.refresh();
        }, "", !ctx.app.read_only() && snap.draft_complete});
    }
    float draft_width = b.measure_text(account_state, TextStyle::caption, 10000).width;
    for (const auto& action : draft_actions) draft_width += tokens::kSpaceS + b.measure_button(action.label, action.icon);
    b.row({[&ctx, &snap, area_label_width, area_picker_width, area_height, area_value](Builder& area) {
        area.row({[area_height](Builder& label) {
            const auto title = T("account.areaTitle");
            label.gap(std::max(0.0f, (area_height - label.measure_text(title, TextStyle::callout, label.width()).height) / 2));
            label.text(title, TextStyle::callout, "textSecondary");
        }, [&ctx, &snap, area_value](Builder& selector) {
            selector.menu_button("guard.area", area_value, T("account.areaTitle") + L"：" + area_value, [&ctx, selected = snap.area] {
                const CampusArea areas[]{CampusArea::automatic, CampusArea::teaching, CampusArea::dormitory};
                HMENU menu = CreatePopupMenu(); if (!menu) return;
                UINT checked = 1;
                for (UINT i = 0; i < 3; ++i) {
                    AppendMenuW(menu, MF_STRING, i + 1, T("area." + std::string(to_string(areas[i])) + ".title").c_str());
                    if (areas[i] == selected) checked = i + 1;
                }
                CheckMenuRadioItem(menu, 1, 3, checked, MF_BYCOMMAND);
                POINT point{};
                if (!GetCursorPos(&point)) { RECT frame{}; GetWindowRect(ctx.hwnd, &frame); point = {frame.left + 80, frame.top + 160}; }
                SetForegroundWindow(ctx.hwnd);
                const UINT result = popup_menu(ctx.hwnd, menu, TPM_RETURNCMD | TPM_NONOTIFY, point);
                DestroyMenu(menu);
                if (result >= 1 && result <= 3) { ctx.app.set_area(areas[result - 1]); ctx.refresh(); }
            }, !ctx.app.read_only() && !snap.busy);
        }, [&ctx, area_height](Builder& info) {
            info.gap((area_height - tokens::kSizeMinTarget) / 2);
            info.icon_button("guard.area.info", info_label("area"), "info", [&ctx] { ctx.open("info:area"); });
        }}, {area_label_width, area_picker_width, tokens::kSizeMinTarget}, tokens::kSpaceS, 1);
    }, [account_state, unsaved = snap.unsaved_changes, draft_actions](Builder& state) {
        if (draft_actions.empty()) {
            state.gap(std::max(0.0f, (tokens::kSizeMinTarget - state.measure_text(account_state, TextStyle::caption, state.width()).height) / 2));
            state.text(account_state, TextStyle::caption, "textSecondary");
        } else {
            float actions_width = 0;
            for (const auto& action : draft_actions) actions_width += state.measure_button(action.label, action.icon);
            actions_width += tokens::kSpaceS * static_cast<float>(draft_actions.size() - 1);
            const float status_width = state.measure_text(account_state, TextStyle::caption, 10000).width;
            if (status_width + tokens::kSpaceS + actions_width <= state.width()) {
                state.row({[account_state, unsaved](Builder& label) {
                    label.gap(std::max(0.0f, (tokens::kSizeMinTarget - label.measure_text(account_state, TextStyle::caption, label.width()).height) / 2));
                    label.text(account_state, TextStyle::caption, unsaved ? "warning" : "textSecondary");
                }, [draft_actions](Builder& actions) { actions.buttons(draft_actions); }}, {0, actions_width}, tokens::kSpaceS, 1);
            } else {
                state.text(account_state, TextStyle::caption, "warning"); state.gap(tokens::kSpaceS); state.buttons(draft_actions);
            }
        }
    }}, {area_width, 0}, tokens::kSpaceM, draft_width);
    if (snap.unsaved_changes || !snap.has_saved) {
        b.gap(tokens::kSpaceS);
        b.button("account.loginOnce", T("action.loginOnce"), ButtonStyle::plain, [&ctx] { ctx.app.login_once(); ctx.refresh(); },
            "log-in", false, snap.draft_complete && !ctx.app.read_only() && !snap.busy);
        b.gap(tokens::kSpaceXs); b.text(T("account.loginOnceNote"), TextStyle::caption, "textTertiary");
    }
    if (!ctx.ui.account_feedback.empty()) {
        b.gap(tokens::kSpaceXs); b.text(F(ctx.ui.account_feedback, {{"store", U("app.store")}}), TextStyle::caption,
            ctx.ui.account_feedback == "account.savedDone" ? "success" : "danger", Role::status, "account.feedback");
    }
}

namespace {
void legacy_guard_header(Builder& b, ViewContext& ctx, const EngineSnapshot& snap,
                         const status::Readiness& ready, bool recover, bool read_only) {
    b.title_row("home.guard", "shield-check", T("dashboard.guard"), TextStyle::headline, "textPrimary", info_label("auto"),
        [&ctx] { ctx.open("info:auto"); }, recover ? T(ready.title) : std::wstring(), ready.tone,
        recover ? std::string(tone_icon(ready.tone)) : std::string(), true);
    b.gap(tokens::kSpaceS);
    b.segmented("guard.mode", L"", {T("mode.manual.title"), T("mode.observe.title"), T("mode.recover.title")},
        snap.mode == MonitoringMode::manual ? 0 : snap.mode == MonitoringMode::observe ? 1 : 2,
        [&ctx](int i) { ctx.app.set_mode(i == 0 ? MonitoringMode::manual : i == 1 ? MonitoringMode::observe : MonitoringMode::recover); ctx.refresh(); },
        !read_only && ctx.app.settings_writable());
    b.gap(8);
}

void legacy_guard_status(Builder& b, ViewContext& ctx, const std::wstring& campus_status) {
    const float top = b.y();
    const float width = std::min(std::max(1.0f, b.width() - tokens::kSizeMinTarget),
        b.measure_text(campus_status, TextStyle::caption, 10000).width);
    const float height = std::max(tokens::kSizeWindowsSectionTitleVisualHeight,
        b.measure_text(campus_status, TextStyle::caption, width).height);
    const float label_height = b.measure_text(campus_status, TextStyle::caption, width).height;
    Widget status; status.kind = Kind::text; status.style = TextStyle::caption; status.color = "textSecondary";
    status.text = campus_status; status.name = campus_status; status.role = Role::status; status.id = "status.campusVerification";
    status.rect = D2D1::RectF(b.left(), top + (height - label_height) / 2,
        b.left() + width, top + (height + label_height) / 2); b.add(std::move(status));
    Widget info; info.kind = Kind::button; info.button = ButtonStyle::plain; info.icon = "info";
    info.id = "guard.memory.info"; info.name = info_label("memory"); info.role = Role::button; info.focusable = true;
    const float left = b.left() + width - tokens::kSpaceXxs;
    info.rect = D2D1::RectF(left, top + (height - tokens::kSizeMinTarget) / 2,
        left + tokens::kSizeMinTarget, top + (height + tokens::kSizeMinTarget) / 2);
    info.action = [&ctx] { ctx.open("info:memory"); }; b.add(std::move(info));
    b.set_y(top + height);
}

void legacy_guard_actions(Builder& b, std::vector<ButtonSpec> actions) {
    float actions_width = actions.empty() ? 0 : tokens::kSpaceS * static_cast<float>(actions.size() - 1);
    for (const auto& action : actions) actions_width += b.measure_button(action.label, action.icon);
    std::vector<ButtonSpec> monitoring, memory;
    for (const auto& action : actions)
        (action.id == "guard.pause" ? monitoring : memory).push_back(action);
    if (actions_width > b.width() && !monitoring.empty() && !memory.empty()) {
        b.buttons(std::move(monitoring)); b.gap(tokens::kSpaceS); b.buttons(std::move(memory));
    } else b.buttons(std::move(actions));
}

void legacy_tutorial_actions(Builder& b, const std::vector<ButtonSpec>& actions,
                             const std::wstring& next_title, std::function<void()> next) {
    const float next_width = std::min(b.width(), b.measure_button(next_title, ""));
    float actions_width = actions.empty() ? 0 : tokens::kSpaceS * static_cast<float>(actions.size() - 1);
    for (const auto& action : actions) actions_width += b.measure_button(action.label, action.icon);
    const auto primary = [next_title, next](Builder& row) { row.button("tutorial.next", next_title, ButtonStyle::primary, next); };
    if (actions_width + tokens::kSpaceS + next_width <= b.width()) {
        b.row({[actions](Builder& row) { row.buttons(actions); }, primary}, {0, next_width}, tokens::kSpaceS, 1);
    } else {
        b.buttons(actions); b.gap(tokens::kSpaceS);
        b.row({[](Builder&) {}, primary}, {0, next_width}, tokens::kSpaceS, 1);
    }
}

void manual_proxy_rules(Builder& b, ViewContext& ctx) {
    const auto rules_title = T("proxyAssistant.manualRules");
    const float rules_text_height = b.measure_text(rules_title, TextStyle::callout_strong,
        std::max(1.0f, b.width() - 22)).height;
    const float rules_height = std::max(tokens::kSizeWindowsSectionTitleVisualHeight, rules_text_height);
    const float rules_target_height = std::max(tokens::kSizeMinTarget, rules_height);
    const float rules_top = b.y();
    Widget disclosure; disclosure.kind = Kind::panel; disclosure.id = "proxy.manualRules";
    disclosure.role = Role::button; disclosure.focusable = true; disclosure.checked = ctx.ui.proxy_rules_expanded;
    disclosure.name = rules_title + L"，" + T(ctx.ui.proxy_rules_expanded ? "disclosure.expanded" : "disclosure.collapsed");
    disclosure.rect = D2D1::RectF(b.left(), rules_top + (rules_height - rules_target_height) / 2,
        b.left() + b.width(), rules_top + (rules_height + rules_target_height) / 2);
    disclosure.radius = tokens::kRadiusSmall;
    disclosure.action = [&ctx] { ctx.ui.proxy_rules_expanded = !ctx.ui.proxy_rules_expanded; ctx.refresh(); };
    b.add(std::move(disclosure));
    b.gap((rules_height - rules_text_height) / 2);
    b.icon_row(ctx.ui.proxy_rules_expanded ? "chevron-down" : "chevron-right", "textSecondary",
        rules_title, TextStyle::callout_strong, "textPrimary", 14);
    b.set_y(rules_top + rules_height);
    if (ctx.ui.proxy_rules_expanded) {
        b.gap(tokens::kSpaceS);
        b.text(T("compat.rules.detail"), TextStyle::callout, "textSecondary", Role::text, "proxy.manualRules.summary");
        b.gap(tokens::kSpaceS);
        b.text(win::widen(compat::rules_text()), TextStyle::mono, "textPrimary");
        b.gap(tokens::kSpaceS);
        const bool copied = ctx.ui.copied == "compat.copyRules";
        b.button("compat.copyRules", T(copied ? "compat.rules.copied" : "compat.rules.copy"), ButtonStyle::secondary, [&ctx] {
            if (ctx.app.copy_rules(ctx.hwnd)) ctx.copied("compat.copyRules"); ctx.refresh();
        }, copied ? "check" : "copy");
    }
}

void network_sheet(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, bool inline_content = false) {
    AppController& app = ctx.app;
    const auto& net = app.network();
    if (!inline_content) b.heading(T("env.details"));
    b.card_begin("surfaceMuted", "", tokens::kSpaceM, tokens::kRadiusMedium);
    const float refresh_width = b.measure_button(T("env.refresh"), "refresh");
    b.row({[&ctx](Builder& title) {
        title.title_row("network.proxyModes", "", T("env.proxyModes"), TextStyle::callout_strong, "textPrimary",
            info_label("proxyModes"), [&ctx] { ctx.open("info:proxyModes"); });
    }, [&ctx, &snap](Builder& button) {
        button.button("network.refresh", T("env.refresh"), ButtonStyle::secondary,
            [&ctx] { ctx.app.refresh_environment(); ctx.refresh(); }, "refresh", false, !snap.busy);
    }}, {0, refresh_width}, tokens::kSpaceS, 120);
    b.gap(tokens::kSpaceS);
    float label_width = 72;
    for (const auto* key : {"env.layer.access", "env.layer.proxy", "env.layer.tunnel", "env.connectionDetails.interfaces",
        "env.connectionDetails.authenticationTarget", "env.connectionDetails.systemPrimary", "env.connectionDetails.campusService"})
        label_width = std::max(label_width, b.measure_text(T(key), TextStyle::callout, 2048).width);
    const auto row = [&b, label_width](const char* key, const std::wstring& value, const char* id, const char* tone = "textPrimary") {
        b.row({[key](Builder& label) { label.text(T(key), TextStyle::callout, "textSecondary"); },
            [value, id, tone](Builder& text) { text.text(value, TextStyle::callout, tone, Role::text, id); }},
            {label_width, 0}, tokens::kSpaceM, 96);
        b.gap(tokens::kSpaceS);
    };
    row("env.layer.access", T("env.access." + net.access), "network.environment.access");
    row("env.layer.proxy", T("env.proxy." + app.proxy_summary().state), "network.environment.proxy");
    row("env.layer.tunnel", T("env.tunnel." + std::string(net.tunnel_known ? net.tunnel.tunnel ? "detected" : "notDetected" : "unknown")),
        "network.environment.tunnel");
    b.divider();
    if (!net.path.interfaces.empty())
        row("env.connectionDetails.interfaces", win::widen(net.path.interfaces), "network.environment.interfaces");
    if (const auto target = app.authentication_target_name(); !target.empty()) {
        row("env.connectionDetails.authenticationTarget", win::widen(target), "network.environment.authenticationTarget");
    }
    if (const auto primary = app.physical_system_primary_name(); !primary.empty()) {
        row("env.connectionDetails.systemPrimary", win::widen(primary), "network.environment.systemPrimary");
    }
    const auto campus = status::campus_verification_key(snap);
    const char* campus_value = campus == "env.campusVerification.checking" ? "checking" :
        campus == "env.campusVerification.confirmed" ? "confirmed" :
        campus == "env.campusVerification.unconfirmed" ? "unconfirmed" : "notChecked";
    row("env.connectionDetails.campusService", T(std::string("env.connectionDetails.") + campus_value),
        "network.environment.campusService", campus == "env.campusVerification.confirmed" ? "success" : "textPrimary");
    if (const auto refreshed = app.environment_refreshed()) {
        b.text(F(app.environment_refresh_incomplete() ? "env.refreshedPartial" : "env.refreshed",
            {{"time", clock_seconds(*refreshed)}}), TextStyle::caption,
            app.environment_refresh_incomplete() ? "warning" : "textSecondary", Role::status, "network.refresh.feedback");
    }
    b.card_end();
    build_egress_notice(b, ctx, "network.egress");
    if (!inline_content) close_button(b, ctx);
}

void sheet_rule(Builder& b, float spacing = tokens::kSpaceM) {
    b.gap(spacing);
    Widget line; line.kind = Kind::divider;
    line.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y());
    b.add(std::move(line));
    b.gap(tokens::kSizeBorderWidth + spacing);
}
}  // namespace

void build_network_comparison(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    AppController& app = ctx.app;
    const auto system = app.system_connectivity();
    const auto direct = app.internet_report();
    b.card_begin("surfaceMuted", "", tokens::kSpaceM, tokens::kRadiusMedium);
    const bool public_check_running = snap.busy && !snap.verifying_memory && !snap.verifying_campus;
    const bool system_check_running = app.system_connectivity_running();
    const bool checking = public_check_running || system_check_running;
    const auto check_label = T(checking ? "action.cancel" : "action.check");
    const auto check_icon = checking ? "x" : "refresh";
    const float check_width = b.measure_button(check_label, check_icon);
    const auto comparison_title = T("env.pathComparison");
    const float title_width = std::min(std::ceil(b.measure_text(comparison_title, TextStyle::callout_strong, 10000).width) + 1,
        std::max(1.0f, b.width() - tokens::kSizeMinTarget));
    const float title_height = b.measure_text(comparison_title, TextStyle::callout_strong, title_width).height;
    const float heading_height = std::max(title_height, tokens::kSizeMinTarget);
    const float heading_top = b.y();
    Widget title; title.kind = Kind::text; title.style = TextStyle::callout_strong; title.color = "textPrimary";
    title.text = title.name = comparison_title; title.role = Role::heading; title.id = "network.comparison.heading";
    title.rect = D2D1::RectF(b.left(), heading_top + (heading_height - title_height) / 2,
        b.left() + title_width, heading_top + (heading_height + title_height) / 2); b.add(std::move(title));
    Widget help; help.kind = Kind::button; help.button = ButtonStyle::plain; help.icon = "info";
    help.id = "network.comparison.info"; help.name = info_label("networkComparison"); help.role = Role::button;
    help.focusable = true; help.rect = D2D1::RectF(b.left() + title_width, heading_top + (heading_height - tokens::kSizeMinTarget) / 2,
        b.left() + title_width + tokens::kSizeMinTarget, heading_top + (heading_height + tokens::kSizeMinTarget) / 2);
    help.action = [&ctx] { ctx.open("info:networkComparison"); }; b.add(std::move(help));
    b.set_y(heading_top + heading_height);
    b.gap(tokens::kSpaceS);
    float option_width = 0;
    for (const auto& label : {T("probe.quick.title"), T("probe.complete.title")})
        option_width = std::max(option_width, b.measure_text(label, TextStyle::body_strong, 10000).width + 16);
    const float picker_width = std::max(190.0f, option_width * 2 + 8);
    const float mode_width = picker_width + tokens::kSizeMinTarget + tokens::kSpaceS;
    b.row({[&ctx, &snap, picker_width](Builder& mode) {
        mode.selector_row("network.probe", L"", {T("probe.quick.title"), T("probe.complete.title")},
            snap.probe_mode == ProbeMode::quick ? 0 : 1,
            [&ctx](int i) { ctx.app.set_probe(i == 0 ? ProbeMode::quick : ProbeMode::complete); ctx.refresh(); },
            info_label("probe"), [&ctx] { ctx.open("info:probe"); }, !snap.busy, picker_width);
    }, [&ctx, &snap, checking, check_label, check_icon](Builder& action) {
        action.button("network.check", check_label, ButtonStyle::secondary, [&ctx, checking] {
            if (checking) ctx.app.cancel(); else ctx.app.check();
            ctx.refresh();
        }, check_icon, false, checking || !snap.busy);
    }}, {0, check_width}, tokens::kSpaceS, mode_width);
    b.gap(tokens::kSpaceM);
    const float site_width = std::max(70.0f, std::ceil(b.measure_text(L"Microsoft", TextStyle::callout_strong, 10000).width));
    const auto path_heading = [](Builder& c, const std::string& path, const std::wstring& label,
                                 const std::optional<double>& checked_at, bool running) {
        c.text(label, TextStyle::callout_strong, "textPrimary", Role::heading, "network.comparison." + path + ".heading");
        if (!running && checked_at) {
            c.gap(tokens::kSpaceXs);
            c.text(win::widen(clock_seconds(*checked_at)), TextStyle::caption, "textSecondary", Role::text,
                "network.comparison." + path + ".time");
        }
    };
    b.row({[](Builder&) {},
        [&app, &system, system_check_running, path_heading](Builder& c) {
            path_heading(c, "system", T("env.systemProbe"), system ? app.system_checked_at() : std::nullopt, system_check_running);
        }, [&app, &direct, public_check_running, path_heading](Builder& c) {
            path_heading(c, "physical", T("env.physicalProbe"), direct ? app.last_checked() : std::nullopt, public_check_running);
        }}, {site_width, 0, 0}, tokens::kSpaceM, 56);
    const auto table_divider = [&b](const std::string& id) {
        b.gap(tokens::kSpaceM);
        Widget line; line.kind = Kind::divider; line.id = "network.comparison.divider." + id;
        line.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y()); b.add(std::move(line));
        b.gap(tokens::kSizeBorderWidth + tokens::kSpaceM);
    };
    const auto endpoint = [](Builder& c, const std::string& id, const EndpointResult* result, bool running) {
        c.text(running ? T("dashboard.checking") : probe_result(result), TextStyle::body,
            !running && result && result->succeeded() ? "success" : "textPrimary", Role::text, id);
    };
    const auto comparison_row = [&b, site_width, system_check_running, public_check_running, endpoint](const std::string& id,
        const std::wstring& label, const EndpointResult* system_result, const EndpointResult* direct_result) {
        b.row({[label](Builder& c) { c.text(label, TextStyle::callout_strong, "textPrimary"); },
            [id, system_result, system_check_running, endpoint](Builder& c) {
                endpoint(c, "network.comparison.system." + id, system_result, system_check_running);
            }, [id, direct_result, public_check_running, endpoint](Builder& c) {
                endpoint(c, "network.comparison.physical." + id, direct_result, public_check_running);
            }}, {site_width, 0, 0}, tokens::kSpaceM, 56);
    };
    table_divider("heading");
    comparison_row("apple", L"Apple", system ? &system->apple : nullptr, direct ? &direct->base.apple : nullptr);
    table_divider("apple");
    comparison_row("microsoft", L"Microsoft", system ? &system->microsoft : nullptr, direct ? &direct->base.microsoft : nullptr);
    b.gap(tokens::kSpaceM); b.text(T("env.pathComparisonNote"), TextStyle::callout, "textSecondary");
    b.card_end();
}

void build_network_details(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    network_sheet(b, ctx, snap, true);
}

void build_website_strategy(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    b.title_row("internet.strategy.heading", "", T("internet.strategy"), TextStyle::callout_strong, "textPrimary",
        info_label("websiteStrategy"), [&ctx] { ctx.open("info:websiteStrategy"); });
    b.gap(tokens::kSpaceXs);
    b.text(T("internet.strategyScope"), TextStyle::caption, "textSecondary", Role::text, "internet.strategy.scope");
    b.gap(tokens::kSpaceS);
    b.segmented("internet.strategy", L"", {T("website.strategy.system.title"), T("website.strategy.direct.title")},
        ctx.app.website_follow_system_proxy() ? 0 : 1,
        [&ctx](int i) { ctx.app.set_website_proxy(i == 0); ctx.refresh(); }, !snap.busy && !ctx.app.read_only());
    b.gap(tokens::kSpaceS);
    b.text(T(ctx.app.website_follow_system_proxy() ? "website.strategy.system.detail" : "website.strategy.direct.detail"),
        TextStyle::caption, "textSecondary", Role::text, "internet.strategy.detail");
}

namespace {
void legacy_proxy_assistant(Builder& b, ViewContext& ctx, const EngineSnapshot& snap) {
    auto& app = ctx.app;
    const bool writable = !app.read_only() && !snap.busy && !app.proxy_config_picking();
    const auto current = [&ctx, serial = ctx.ui.confirmation_serial, revision = app.proxy_config_revision()] {
        return active_confirmation(ctx.ui, "proxyAssistant", serial) &&
               revision == ctx.app.proxy_config_revision() && !ctx.app.proxy_config_picking();
    };
    b.text(T("proxyAssistant.intro"), TextStyle::callout, "textSecondary", Role::text, "proxy.intro");
    b.gap(tokens::kSpaceM);
    build_egress_notice(b, ctx, "proxy.egress");
    b.card_begin("surface", "border", tokens::kSpaceM, tokens::kRadiusLarge);
    const char* names[]{"verge", "mihomo", "singbox"};
    const auto select_client = [&ctx, current](int client) {
        if (!current() || (!ctx.ui.proxy_client_picker && ctx.ui.proxy_assistant_client >= 0)) return;
        if (client >= 0 && client < 3) ctx.app.set_proxy_config_format(static_cast<proxyassist::Format>(client));
        ctx.ui.proxy_assistant_client = client; ctx.ui.proxy_client_picker = false;
        ctx.ui.proxy_advanced_expanded = false; ctx.ui.proxy_rules_expanded = false;
        ctx.ui.proxy_verge_tun_expanded = false;
        ctx.refresh();
    };
    const auto client_button = [&b, select_client](const char* id, int client, const std::wstring& title) {
        const float icon_size = tokens::kSizeSheetAccessoryIcon;
        const float label_width = std::max(1.0f, b.width() - icon_size - tokens::kSpaceM);
        const float label_height = b.measure_text(title, TextStyle::body, label_width).height;
        const float height = std::max(tokens::kSizeMinTarget, label_height + tokens::kSpaceS * 2);
        const float top = b.y();
        Widget item; item.kind = Kind::panel; item.id = id; item.text = title; item.name = title;
        item.role = Role::button; item.focusable = true; item.radius = tokens::kRadiusSmall;
        item.rect = D2D1::RectF(b.left(), top, b.left() + b.width(), top + height);
        item.action = [select_client, client] { select_client(client); }; b.add(std::move(item));
        b.text_at(title, TextStyle::body, "textPrimary", b.left(), label_width, top + (height - label_height) / 2);
        Widget arrow; arrow.kind = Kind::icon; arrow.icon = "chevron-right"; arrow.color = "textSecondary";
        arrow.rect = D2D1::RectF(b.left() + b.width() - icon_size, top + (height - icon_size) / 2,
            b.left() + b.width(), top + (height + icon_size) / 2);
        b.add(std::move(arrow)); b.set_y(top + height);
    };
    const auto fixed_target = [&b, &ctx](const std::string& id, const std::string& copy_id, const std::string& label,
                                       const std::string& copy_label, const std::string& value) {
        b.gap(tokens::kSpaceS);
        const auto button_label = T(ctx.ui.copied == copy_id ? "action.copied" : copy_label);
        const float button_width = b.measure_button(button_label, "copy");
        const auto target_text = T(label);
        const auto copy_action = [&ctx, copy_id, value] {
            if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, value)) ctx.copied(copy_id);
            ctx.refresh();
        };
        const float target_width = b.width() - (button_width + tokens::kSpaceS);
        if (target_width < 144) {
            b.text(target_text, TextStyle::callout, "textPrimary", Role::text, id);
            b.gap(tokens::kSpaceXs);
            b.button(copy_id, button_label, ButtonStyle::plain, copy_action, "copy");
            return;
        }
        const float target_height = b.measure_text(target_text, TextStyle::callout, target_width).height;
        const float button_height = std::max(tokens::kSizeMinTarget, b.measure_text(button_label, TextStyle::body_strong, 10000).height + 20);
        const float row_height = std::max(target_height, button_height), top = b.y();
        b.row({[target_text, id, top, row_height, target_height](Builder& col) {
                col.set_y(top + (row_height - target_height) / 2);
                col.text(target_text, TextStyle::callout, "textPrimary", Role::text, id);
            }, [copy_action, copy_id, button_label, top, row_height, button_height](Builder& col) {
                col.set_y(top + (row_height - button_height) / 2);
                col.button(copy_id, button_label, ButtonStyle::plain, copy_action, "copy");
            }}, {0, button_width}, tokens::kSpaceS, 144);
        b.set_y(top + row_height);
    };
    const int selected_client = ctx.ui.proxy_client_picker ? -1 : ctx.ui.proxy_assistant_client;
    if (ctx.ui.proxy_client_picker || ctx.ui.proxy_assistant_client < 0) {
        b.text(T("proxyAssistant.client"), TextStyle::headline, "textPrimary", Role::heading, "proxy.client.heading");
        b.gap(tokens::kSpaceS); client_button("proxy.format.verge", 0, T("proxyAssistant.format.verge"));
        sheet_rule(b, 0); client_button("proxy.client.v2rayn", 4, T("proxyAssistant.format.v2rayn"));
        sheet_rule(b, 0); client_button("proxy.client.party", 5, T("proxyAssistant.format.party"));
        sheet_rule(b, 0); client_button("proxy.client.generic", 3, T("proxyAssistant.format.generic"));
        b.gap(tokens::kSpaceM);
        b.button("proxy.fileOptions", T("proxyAssistant.fileOptions"), ButtonStyle::plain, [&ctx] {
            ctx.ui.proxy_file_choices_expanded = !ctx.ui.proxy_file_choices_expanded; ctx.refresh();
        }, ctx.ui.proxy_file_choices_expanded ? "chevron-down" : "chevron-right");
        if (ctx.ui.proxy_file_choices_expanded) {
            for (int i = 1; i < 3; ++i) {
                b.gap(tokens::kSpaceS);
                b.button(std::string("proxy.format.") + names[i], T(std::string("proxyAssistant.format.") + names[i]), ButtonStyle::plain,
                    [select_client, i] { select_client(i); });
            }
        }
    } else {
        const auto client = ctx.ui.proxy_assistant_client;
        const auto key = client == 3 ? "generic" : client == 4 ? "v2rayn" : client == 5 ? "party" :
            client >= 0 && client < 3 ? names[client] : "generic";
        const auto title = T(std::string("proxyAssistant.format.") + key);
        const auto change = T("proxyAssistant.changeClient");
        const auto style = TextStyle::body_strong;
        const float icon = tokens::kSizeSheetAccessoryIcon;
        const auto change_size = b.measure_text(change, style, 10000);
        const float change_width = std::ceil(change_size.width) + 1;
        const float trailing_width = change_width + tokens::kSpaceS + icon;
        const bool inline_title = b.measure_text(title, style, 10000).width + tokens::kSpaceM + trailing_width <= b.width();
        const float title_width = inline_title ? b.width() - tokens::kSpaceM - trailing_width : b.width();
        const auto title_size = b.measure_text(title, style, title_width);
        const float line_height = std::max(tokens::kSizeMinTarget, std::max(title_size.height, change_size.height));
        const float header_height = inline_title ? line_height : title_size.height + tokens::kSpaceXs + std::max(tokens::kSizeMinTarget, change_size.height);
        const float top = b.y();
        Widget target; target.kind = Kind::panel; target.id = "proxy.changeClient"; target.role = Role::button;
        target.name = title + L"，" + change; target.focusable = true; target.radius = tokens::kRadiusSmall;
        target.rect = D2D1::RectF(b.left(), top, b.left() + b.width(), top + header_height);
        target.action = [&ctx, current, client] {
            if (!current() || ctx.ui.proxy_client_picker || ctx.ui.proxy_assistant_client != client) return;
            ctx.app.close_proxy_assistant();
            ctx.ui.proxy_client_picker = true;
            ctx.ui.proxy_assistant_client = -1;
            ctx.refresh();
        }; b.add(std::move(target));
        const float title_top = inline_title ? top + (header_height - title_size.height) / 2 : top;
        Widget label; label.kind = Kind::text; label.id = "proxy.selectedClient"; label.role = Role::heading;
        label.text = title; label.name = title; label.style = style;
        label.rect = D2D1::RectF(b.left(), title_top, b.left() + title_width, title_top + title_size.height); b.add(std::move(label));
        const float change_top = top + header_height - (std::max(tokens::kSizeMinTarget, change_size.height) + change_size.height) / 2;
        Widget action_label; action_label.kind = Kind::text; action_label.id = "proxy.changeClient.label";
        action_label.text = change; action_label.name = change; action_label.style = style; action_label.color = "accent"; action_label.role = Role::text;
        action_label.rect = D2D1::RectF(b.left() + b.width() - trailing_width, change_top,
            b.left() + b.width() - tokens::kSpaceS - icon, change_top + change_size.height); b.add(std::move(action_label));
        Widget arrow; arrow.kind = Kind::icon; arrow.id = "proxy.changeClient.icon"; arrow.icon = "chevron-down"; arrow.color = "accent";
        const float center = change_top + change_size.height / 2;
        arrow.rect = D2D1::RectF(b.left() + b.width() - icon, center - icon / 2, b.left() + b.width(), center + icon / 2);
        b.add(std::move(arrow)); b.set_y(top + header_height);
    }
    const char* name = names[static_cast<int>(app.proxy_config_format())];
    const bool file_client = selected_client >= 0 && selected_client < 3;
    const bool verge = selected_client == 0;
    if (selected_client >= 0) {
        sheet_rule(b, tokens::kSpaceS);
        b.text(T("proxyAssistant.stepsTitle"), TextStyle::callout_strong, "textPrimary", Role::heading, "proxy.steps.heading");
        b.gap(tokens::kSpaceM);
    } else b.gap(tokens::kSpaceS);
    if (selected_client == 3) {
        b.text(T("proxyAssistant.generic.scope"), TextStyle::callout, "textSecondary", Role::status, "proxy.generic.scope");
        b.gap(tokens::kSpaceM);
        b.text(T("proxyAssistant.generic.step1"), TextStyle::callout, "textPrimary");
        b.gap(tokens::kSpaceM);
        b.text(T("proxyAssistant.generic.step2"), TextStyle::callout, "textPrimary");
        fixed_target("proxy.generic.domain", "proxy.generic.copyDomain", "proxyAssistant.generic.domain", "proxyAssistant.generic.copyDomain", "net.szu.edu.cn");
        fixed_target("proxy.generic.address", "proxy.generic.copyAddress", "proxyAssistant.generic.address", "proxyAssistant.generic.copyAddress", "172.30.255.42");
        b.gap(tokens::kSpaceM);
        b.text(T("proxyAssistant.generic.step3"), TextStyle::callout, "textPrimary");
    } else if (selected_client == 4) {
        b.text(T("proxyAssistant.v2rayn.scope"), TextStyle::callout, "textSecondary");
        b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.v2rayn.step1"), TextStyle::callout, "textPrimary");
        b.gap(tokens::kSpaceM);
        b.button("proxy.v2rayn.copyRules", T(ctx.ui.copied == "proxy.v2rayn.copyRules" ? "action.copied" : "proxyAssistant.v2rayn.copy"),
            ButtonStyle::secondary, [&ctx] {
                if (!ctx.app.offline_smoke() && win::copy_to_clipboard(ctx.hwnd, proxyassist::v2rayn_rules())) ctx.copied("proxy.v2rayn.copyRules");
                ctx.refresh();
            }, "copy");
        b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.v2rayn.step2"), TextStyle::callout, "textPrimary");
        b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.v2rayn.step3"), TextStyle::callout, "textPrimary");
        b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.v2rayn.limit"), TextStyle::caption, "textSecondary");
    } else if (selected_client == 5) {
        b.text(T("proxyAssistant.party.scope"), TextStyle::callout, "textSecondary");
        b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.party.step1"), TextStyle::callout, "textPrimary");
        b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.party.step2"), TextStyle::callout, "textPrimary");
        fixed_target("proxy.party.domain", "proxy.party.domain.copy", "proxyAssistant.verge.domain", "proxyAssistant.generic.copyDomain", "net.szu.edu.cn");
        fixed_target("proxy.party.address", "proxy.party.address.copy", "proxyAssistant.verge.address", "proxyAssistant.party.copyAddress", "172.30.255.42/32");
        b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.party.step3"), TextStyle::callout, "textPrimary");
    } else if (!file_client) {
        b.text(T("proxyAssistant.chooseClient"), TextStyle::callout, "textSecondary", Role::status, "proxy.chooseClient");
    }
    if (file_client) {
        b.text(T(std::string("proxyAssistant.guide.") + name), TextStyle::callout, "textSecondary");
        b.gap(tokens::kSpaceM);
        if (verge) {
            b.text(T("proxyAssistant.verge.step1"), TextStyle::callout, "textPrimary");
            b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.verge.step2"), TextStyle::callout, "textPrimary");
            fixed_target("proxy.verge.domain", "proxy.verge.copyDomain", "proxyAssistant.verge.domain", "proxyAssistant.generic.copyDomain", "net.szu.edu.cn");
            fixed_target("proxy.verge.address", "proxy.verge.copyAddress", "proxyAssistant.verge.address", "proxyAssistant.party.copyAddress", "172.30.255.42/32");
            b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.verge.step3"), TextStyle::callout, "textPrimary");
            b.gap(tokens::kSpaceM);
            b.button("proxy.verge.tunSteps", T("proxyAssistant.verge.tunSteps"), ButtonStyle::plain, [&ctx] {
                ctx.ui.proxy_verge_tun_expanded = !ctx.ui.proxy_verge_tun_expanded; ctx.refresh();
            }, ctx.ui.proxy_verge_tun_expanded ? "chevron-down" : "chevron-right");
            if (ctx.ui.proxy_verge_tun_expanded) { b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.verge.tunDetail"), TextStyle::callout, "textSecondary", Role::text, "proxy.verge.tunDetail"); }
            b.gap(tokens::kSpaceM);
            b.button("proxy.advanced", T("proxyAssistant.advanced"), ButtonStyle::plain, [&ctx] {
                ctx.ui.proxy_advanced_expanded = !ctx.ui.proxy_advanced_expanded; ctx.refresh();
            }, ctx.ui.proxy_advanced_expanded ? "chevron-down" : "chevron-right");
        } else {
            b.text(T(std::string("proxyAssistant.fileSteps.") + name), TextStyle::callout, "textPrimary", Role::text, "proxy.fileSteps");
        }
    }
    const bool file_editor = file_client && (!verge || ctx.ui.proxy_advanced_expanded);
    if (file_editor) {
        const auto selected = [&ctx, current, selected_client] {
            return current() && !ctx.ui.proxy_client_picker && selected_client == ctx.ui.proxy_assistant_client &&
                   (selected_client != 0 || ctx.ui.proxy_advanced_expanded) &&
                   selected_client == static_cast<int>(ctx.app.proxy_config_format());
        };
        if (verge) {
            b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.script.step1"), TextStyle::callout, "textPrimary");
            b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.script.step2"), TextStyle::callout, "textPrimary");
            b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.script.step3"), TextStyle::callout, "textPrimary");
            b.gap(tokens::kSpaceM);
            b.button("proxy.copyScript", T(ctx.ui.copied == "proxy.copyScript" ? "action.copied" : "proxyAssistant.copy"), ButtonStyle::secondary, [&ctx] {
                if (ctx.app.copy_proxy_script(ctx.hwnd)) ctx.copied("proxy.copyScript"); ctx.refresh();
            }, ctx.ui.copied == "proxy.copyScript" ? "check" : "copy");
            b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.copyDetail"), TextStyle::caption, "textSecondary");
            b.gap(tokens::kSpaceM); b.text(T("proxyAssistant.scriptFile"), TextStyle::callout, "textSecondary");
        }
        b.gap(tokens::kSpaceS);
        b.text(T("proxyAssistant.scope"), TextStyle::callout, "textSecondary");
        b.gap(tokens::kSpaceM);
        b.button("proxy.select", T("proxyAssistant.select"), ButtonStyle::secondary, [&ctx, selected] {
            if (!selected()) return;
            ctx.app.prepare_proxy_config(ctx.hwnd); ctx.refresh();
        }, "search", false, writable);
        const auto& preview = app.proxy_config_preview();
        if (preview.ready) {
            b.gap(tokens::kSpaceM);
            b.text(F("proxyAssistant.file", {{"name", preview.filename}}), TextStyle::callout, "textSecondary", Role::text, "proxy.file");
            if (preview.changed) {
                b.gap(tokens::kSpaceS);
                b.text(T("proxyAssistant.preview"), TextStyle::callout_strong, "textPrimary", Role::heading);
                for (const auto& change : preview.changes) {
                    b.gap(tokens::kSpaceS);
                    b.icon_row("check", "accent", T("proxyAssistant.change." + change), TextStyle::callout, "textPrimary", 16);
                }
                b.gap(tokens::kSpaceM);
                b.button("proxy.save", T("proxyAssistant.save"), ButtonStyle::primary, [&ctx, selected] {
                    if (!selected()) return;
                    ctx.app.apply_proxy_config(); ctx.refresh();
                }, "check", false, writable);
            }
        }
        if (!app.proxy_config_feedback().empty()) {
            b.gap(tokens::kSpaceM);
            b.text(T(app.proxy_config_feedback()), TextStyle::callout,
                app.proxy_config_feedback().starts_with("proxyAssistant.error.") ? "warning" : "textPrimary", Role::status, "proxy.feedback");
        }
        b.gap(tokens::kSpaceM);
        b.text(T(std::string("proxyAssistant.reload.") + name), TextStyle::callout, "textSecondary");
    }
    if (selected_client == 0 || selected_client >= 3) {
        sheet_rule(b);
        b.text(T("proxyAssistant.ruleMode"), TextStyle::caption, "textSecondary", Role::text, "proxy.modeHint");
    }
    if (file_editor && selected_client != 2) { b.gap(tokens::kSpaceM); manual_proxy_rules(b, ctx); }
    b.card_end();
    b.gap(tokens::kSpaceM);
    b.card_begin("surface", "border", tokens::kSpaceM, tokens::kRadiusLarge);
    b.title_row("proxy.check", "", T("proxyAssistant.checkTitle"), TextStyle::headline, "textPrimary",
        info_label("addressResolution"), [&ctx] { ctx.open("info:addressResolution"); }, {}, {}, {}, true);
    b.gap(tokens::kSpaceS);
    b.text(T("proxyAssistant.testDetail"), TextStyle::caption, "textSecondary", Role::text, "proxy.check.detail");
    b.gap(tokens::kSpaceM);
    const auto compat = app.compat();
    b.button("proxy.test", T(compat.running ? "action.stopDiagnosis" : "proxyAssistant.test"), ButtonStyle::secondary, [&ctx] {
        if (ctx.app.compat().running) ctx.app.cancel_compat(); else ctx.app.run_compat(true);
        ctx.refresh();
    }, compat.running ? "x" : "refresh", false, !snap.busy);
    if (compat.running || compat.done) {
        b.gap(tokens::kSpaceM); campus_diagnosis_result(b, ctx);
    }
    b.card_end();
    const bool has_backup = app.proxy_config_has_backup();
    if (file_editor || has_backup) { b.gap(tokens::kSpaceL); b.text(T("proxyAssistant.backup"), TextStyle::caption, "textSecondary"); }
    if (app.read_only()) { b.gap(tokens::kSpaceS); b.text(T("proxyAssistant.readonly"), TextStyle::caption, "textSecondary"); }
    if (file_editor || has_backup) {
        b.gap(tokens::kSpaceS);
        b.button("proxy.restore", T("proxyAssistant.restore"), ButtonStyle::plain, [&ctx, current] {
            if (current() && ctx.app.proxy_config_has_backup()) ctx.open("proxyRestore");
        },
            "", false, writable && has_backup);
    }
    if (has_backup) {
        b.gap(tokens::kSpaceS);
        b.button("proxy.discard", T("proxyAssistant.discard"), ButtonStyle::plain, [&ctx, current] {
            if (current() && ctx.app.proxy_config_has_backup()) ctx.open("proxyDiscard");
        }, "", false, writable);
    }
}

void legacy_dialog_actions(Builder& b, const std::vector<ButtonSpec>& actions, float gap) {
    std::vector<std::function<void(Builder&)>> cells{[](Builder&) {}};
    std::vector<float> widths{0};
    for (const auto& action : actions) {
        widths.push_back(std::min(b.width(), b.measure_button(action.label, action.icon)));
        cells.push_back([action](Builder& row) {
            row.button(action.id, action.label, action.style, action.action, action.icon, false, action.enabled);
        });
    }
    b.row(std::move(cells), std::move(widths), gap, 1);
}

void legacy_overlay(Builder& b, ViewContext& ctx, const std::string& name,
                    const EngineSnapshot& snap, const status::Presentation& p) {
    if (name == "proxyAssistant") return legacy_proxy_assistant(b, ctx, snap);
    if (name == "accountDelete") return deletion_detail(b, ctx, snap, false);
    if (name == "network") return network_sheet(b, ctx, snap);
    if (name == "help") return build_compact_help(b, ctx);
    if (name == "about") return build_compact_about(b, ctx);
    if (!compact_dialog(name)) return tutorial(b, ctx, snap, p);

    std::vector<ButtonSpec> actions;
    if (name == "proxyDiscard" || name == "proxyRestore") {
        const bool discard = name == "proxyDiscard";
        b.text(T(discard ? "proxyAssistant.discardDetail" : "proxyAssistant.restoreDetail"), TextStyle::callout, "textSecondary");
        actions = backup_actions(ctx, name, snap);
    } else {
        if (name == "settingsDirty") {
            b.text(T("compact.dirty.title"),TextStyle::title,"textPrimary",Role::heading,"settings.dirty.title");
            b.gap(10);
        }
        confirmation_body(b, ctx, name, snap, actions);
    }
    if (name == "settingsDirty") {
        b.gap(22);
        b.divider();
        b.gap(20);
        form_commands(b, actions, true);
    } else if (!actions.empty()) {
        b.gap(tokens::kSpaceM);
        legacy_dialog_actions(b, actions, tokens::kSpaceS);
    }
}
}  // namespace

void build_account_deletion_actions(Builder& b, ViewContext& ctx) {
    legacy_dialog_actions(b, deletion_actions(ctx), tokens::kSpaceM);
}
