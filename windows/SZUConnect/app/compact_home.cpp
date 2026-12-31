#include "compact_home.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "compact_history.hpp"
#include "compact_window.hpp"
#include "dialog_window.hpp"
#include "menu_flyout.hpp"
#include "szu_design.hpp"

namespace szu::app {
namespace {

namespace size = design::size;
constexpr float kInset = size::pad;
constexpr float kGap = 8;
constexpr float kTarget = size::control_height;
constexpr float kSplit = CompactWindow::split_width;

float natural_width(Builder& b, const std::wstring& text, TextStyle style) {
    return text.empty() ? 0.0f : std::ceil(b.measure_text(text, style, 10000).width) + 1;
}

Widget& button(Builder& b, D2D1_RECT_F rect, std::string id, std::wstring name, std::function<void()> action,
               bool enabled = true, ButtonStyle style = ButtonStyle::plain, std::string icon = {}) {
    Widget w;
    w.kind = Kind::button;
    w.control = CompactControl::button;
    w.button = style;
    w.role = Role::button;
    w.id = std::move(id);
    w.name = std::move(name);
    w.style = style == ButtonStyle::plain ? TextStyle::caption : TextStyle::caption_strong;
    w.color = style == ButtonStyle::plain ? "textSecondary" : "textPrimary";
    if (icon.empty()) w.text = w.name;
    w.icon = std::move(icon);
    w.rect = rect;
    w.radius = size::control_radius;
    w.enabled = enabled;
    w.focusable = true;
    w.action = std::move(action);
    return b.add(std::move(w));
}

Widget& text_at(Builder& b, D2D1_RECT_F rect, std::string id, std::wstring value, TextStyle style,
                Role role = Role::text, bool truncate = false) {
    Widget w;
    w.id = std::move(id);
    w.kind = Kind::text;
    w.role = role;
    w.live = role == Role::status;
    w.text = w.name = std::move(value);
    w.style = style;
    w.color = w.live ? "textPrimary" : "textSecondary";
    w.rect = rect;
    w.compact = truncate;
    return b.add(std::move(w));
}

std::string_view decline_identity(const EngineSnapshot& snap, const AppController& app) {
    if (!app.observing_network() || snap.sleeping || !snap.network_available || snap.multiple_networks) return {};
    const auto& path = app.network().path;
    if (!path.link_active || path.physical_candidates.size() != 1 || path.descriptors.size() != 1) return {};
    const auto& route = path.physical_candidates.front();
    const auto& descriptor = route.descriptor;
    const auto gateway = descriptor.raw.find("gw");
    if (gateway == descriptor.raw.end() || gateway->second.empty() || !descriptor.reliable() ||
        (snap.authentication_route && *snap.authentication_route != route)) return {};
    // The physical inventory hashes the interface, addresses, gateway, DNS
    // and attachment descriptor together. A label or SSID alone never qualifies.
    return route.identity;
}

CompactStatus current_state(ViewContext& ctx, const EngineSnapshot& snap) {
    return compact_status(ctx.app, snap, status::present(status::input_from(snap)),
                          AppController::wall_now(), ctx.ui.declined_prompt(snap, ctx.app));
}

void offer_form(ViewContext& ctx, const EngineSnapshot& snap, CompactRevision revision, bool setup) {
    auto& ui = ctx.ui;
    ++ui.home_form_generation;
    ui.auto_login_prompt = true;
    ui.home_form_offered = true;
    ui.home_enable_after_save = setup;
    ui.home_form_revision = revision;
    ui.begin_home_area(snap);
    ui.home_form_had_draft = snap.unsaved_changes;
    ui.show_password = false;
    ui.account_feedback.clear();
}

void dismiss_form(ViewContext& ctx) {
    auto& ui = ctx.ui;
    ui.auto_login_prompt = false;
    ui.show_password = false;
    ui.account_feedback.clear();
    ui.home_enable_after_save = false;
    ui.reload_account_inputs = true;
}

struct FormRevision {
    std::uint64_t generation, draft;
    CampusArea area;

    bool active(const ViewContext& ctx) const {
        const auto& ui = ctx.ui;
        return ui.auto_login_prompt && !ui.home_form_suspended && ui.overlays.empty() &&
               generation == ui.home_form_generation && draft == ctx.app.draft_revision() && area == ui.home_form_area;
    }
};

void automatic_changed(ViewContext& ctx, bool enabled) {
    auto& ui = ctx.ui;
    const auto now = ctx.app.snapshot();
    if (enabled) {
        ui.home_denied_epoch.reset();
        if (!ui.home_taskbar_offered) ui.home_taskbar_hint = ui.home_taskbar_offered = true;
    } else {
        ui.home_taskbar_hint = false;
    }
    ui.home_feedback = T(enabled ? "compact.panel.enabled" : "compact.panel.disabled");
    ui.home_recovery_id.reset();
    ui.home_feedback_epoch = now.epoch;
    ui.home_feedback_until = AppController::wall_now() + 5;
}

void apply_form(ViewContext& ctx, FormRevision form, CompactRevision shown, bool login, bool enable = false, bool remember = false) {
    auto& ui = ctx.ui;
    const auto snap = ctx.app.snapshot();
    if (!form.active(ctx) || snap.read_only || snap.busy || snap.sleeping || (!login && ctx.app.credential_read_failed()) ||
        !snap.draft_complete) return ctx.refresh();
    const auto state = current_state(ctx, snap);
    const bool area_changed = ui.home_area_pending(snap);
    if ((enable && !ui.home_enable_after_save) || ((enable || area_changed) && !ctx.app.settings_writable()))
        return ctx.refresh();
    if ((enable || login || area_changed) &&
        (state.revision != shown || ui.home_form_revision.epoch != state.revision.epoch ||
         ui.home_form_revision.context != state.revision.context || (area_changed && !ui.home_area_current(snap)))) {
        ++ui.home_form_generation;
        ui.home_form_revision = state.revision;
        if (area_changed) ui.confirm_home_area(snap);
        ui.account_feedback = "compact.home.changed";
        ui.show_password = false;
        return ctx.refresh();
    }
    if (login) {
        if (enable || area_changed || ctx.app.account_area_review_required() || !compact_can_login_once(snap, state))
            return ctx.refresh();
        if (remember && !snap.can_login_and_remember) return ctx.refresh();
        dismiss_form(ctx);
        if (remember) ctx.app.login_and_remember();
        else ctx.app.login_once();
        return ctx.refresh();
    }
    switch (ctx.app.save_account(area_changed ? ui.home_form_area : snap.area)) {
        case ConnectionEngine::SaveResult::invalid:
            ui.account_feedback = "account.invalid";
            return ctx.refresh();
        case ConnectionEngine::SaveResult::failed: {
            const auto& notice = ctx.app.notice();
            ui.account_feedback = notice == "compact.home.areaFailed" || notice == "compact.home.reviewArea"
                ? notice : "account.saveFailed";
            ui.show_password = false;
            return ctx.refresh();
        }
        case ConnectionEngine::SaveResult::saved:
        case ConnectionEngine::SaveResult::unchanged:
            break;
    }
    if (ctx.app.account_area_review_required()) {
        const auto saved = ctx.app.snapshot();
        ui.confirm_home_area(saved);
        ui.home_form_revision = current_state(ctx, saved).revision;
        ui.account_feedback = "compact.home.reviewAuto";
        ui.show_password = false;
        return ctx.refresh();
    }
    ui.finish_home_area();
    if (enable && !ctx.app.set_auto_login(true)) {
        ui.account_feedback = "compact.home.noAuto";
        ui.show_password = false;
        return ctx.refresh();
    }
    if (enable) automatic_changed(ctx, true);
    dismiss_form(ctx);
    ctx.refresh();
}

}

void UiState::decline_prompt(const EngineSnapshot& snap, const AppController& app) {
    home_denied_epoch = snap.epoch;
    const auto identity = decline_identity(snap, app);
    if (identity.empty() || std::find(declined_attachments.begin(), declined_attachments.end(), identity) !=
                            declined_attachments.end()) return;
    if (declined_attachments.size() >= NetworkMemory::kLimit) declined_attachments.erase(declined_attachments.begin());
    declined_attachments.emplace_back(identity);
}

std::optional<std::uint64_t> UiState::declined_prompt(const EngineSnapshot& snap, const AppController& app) const {
    if (home_denied_epoch == snap.epoch) return snap.epoch;
    if (declined_attachments.empty()) return std::nullopt;
    const auto identity = decline_identity(snap, app);
    if (!identity.empty() && std::find(declined_attachments.begin(), declined_attachments.end(), identity) !=
                            declined_attachments.end()) return snap.epoch;
    return std::nullopt;
}

bool compact_defer_account_edits(ViewContext& ctx) {
    const auto snap = ctx.app.snapshot();
    if (!snap.unsaved_changes && !ctx.ui.home_area_pending(snap)) return false;
    dismiss_form(ctx);
    return true;
}

bool compact_can_login_once(const EngineSnapshot& snap, const CompactStatus& state) {
    return !snap.read_only && !snap.busy && !snap.sleeping && snap.network_available && snap.draft_complete &&
           !snap.recovery_write_failed && (snap.recovery_repaired ? snap.repair_login_allowed() :
                                         !snap.paused && snap.holds.empty()) &&
           snap.cooldown_remaining.value_or(0) <= 0 &&
           !snap.needs_selection && !snap.conflicting_campus_hints && snap.mode != MonitoringMode::observe &&
           !state.system_only && !state.cancel && (state.offers("loginForm") || state.offers("login"));
}

void compact_check(ViewContext& ctx, const CompactRevision& revision, bool cancel, bool full, bool immediate) {
    if (!(immediate && cancel) && ctx.ui.home_last_check && GetTickCount64() - ctx.ui.home_last_check < 400) return;
    if (cancel && revision.check) {
        if (!ctx.app.cancel_check(revision.check)) return ctx.refresh();
    } else {
        const auto state = current_state(ctx, ctx.app.snapshot());
        if (state.revision != revision) return ctx.refresh();
        if (cancel) {
            if (!state.cancel) return ctx.refresh();
            if (state.offers("cancelWiFi")) ctx.app.cancel_wifi_search();
            else ctx.app.cancel();
        } else {
            if (state.cancel || state.line.busy || !(state.refresh_enabled || state.offers(full ? "complete" : "check"))) return;
            if (!(full ? ctx.app.check_complete() : ctx.app.check())) return ctx.refresh();
        }
    }
    ctx.ui.home_last_check = GetTickCount64();
    ctx.refresh();
}

namespace {

void perform_home_action(ViewContext& ctx, const std::string& action, const CompactRevision& revision,
                         AppController::LoginOrigin origin = AppController::LoginOrigin::panel) {
    if (action == "cancel" && revision.check) return compact_check(ctx, revision, true);
    const auto snap = ctx.app.snapshot();
    const auto state = current_state(ctx, snap);
    if (state.revision != revision || !state.offers(action)) return ctx.refresh();
    if (action == "account" || action == "area") return ctx.open("account");
    const bool choose_area = action == "teaching" || action == "dormitory";
    const bool edit_account = action == "loginForm" || action == "update";
    if ((action == "login" || action == "loginRemember" || edit_account || choose_area) && ctx.ui.home_area_pending(snap)) {
        if (ctx.ui.home_form_suspended) return ctx.open("reviewPanelArea");
        return compact_review_pending_area(ctx, false);
    }
    if ((action == "resume" || action == "once" || action == "allow" || action == "loginRemember") &&
        (ctx.pending_area(snap) || ctx.app.account_area_review_required())) return ctx.open("reviewPanelArea");
    if (action == "remember" || action == "trust") return ctx.open("memory");
    if (action == "guard" || action == "network" || action == "settings" || action == "wifi" ||
        action == "proxyAssistant" || action == "wirelessSettings" || action == "locationSettings") return ctx.open(action);
    if (edit_account) {
        if (ctx.ui.home_form_suspended) return ctx.open("account");
        if (!snap.read_only) offer_form(ctx, snap, revision, false);
    } else if (action == "deny") ctx.ui.decline_prompt(snap, ctx.app);
    else if (action == "once") ctx.app.trust();
    else if (action == "allow") ctx.app.remember_network();
    else if (choose_area) {
        if (snap.read_only || snap.busy || snap.sleeping) return ctx.refresh();
        const auto area = action == "teaching" ? CampusArea::teaching : CampusArea::dormitory;
        if (snap.unsaved_changes) {
            ctx.ui.begin_home_area(snap);
            ctx.ui.home_form_area = area;
            ctx.ui.show_password = false;
            if (ctx.ui.home_form_suspended) {
                ++ctx.ui.home_form_generation;
                return ctx.open(ctx.ui.home_area_pending(snap) ? "reviewPanelArea" : "account");
            }
            offer_form(ctx, snap, revision, false);
        } else if (ctx.app.set_area(area) && ctx.app.check()) ctx.ui.home_last_check = GetTickCount64();
    } else if (action == "verify") ctx.app.verify_campus_service();
    else if (action == "searchWiFi") ctx.app.search_wifi_once();
    else if (action == "retryWiFi") ctx.app.retry_wifi_search();
    else if (action == "check" || action == "complete")
        return compact_check(ctx, revision, false, action == "complete" || (!ctx.app.offline_smoke() && GetKeyState(VK_SHIFT) < 0));
    else if (action == "cancel" || action == "cancelWiFi") return compact_check(ctx, revision, true);
    else if (action == "loginRemember" && snap.can_login_and_remember && compact_can_login_once(snap, state))
        ctx.app.login_and_remember(origin);
    else if (action == "login" && compact_can_login_once(snap, state)) {
        if (!snap.recovery_repaired && snap.last_report && snap.last_report->online()) {
            if (compact_can_preflight(ctx.app,snap) && snap.last_report->campus_recoverable_partial())
                ctx.app.preflight_login(snap,origin);
        } else ctx.app.connect(origin);
    } else if (action == "releaseTLS") return compact_release_tls(ctx);
    else if (action == "resume") {
        if (ctx.app.offline_smoke() || !ctx.ui.overlays.empty() || snap.unsaved_changes || snap.holds.empty() ||
            !IsWindow(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd)) return;
        const auto draft = ctx.app.draft_revision();
        if (!confirm_dialog(ctx.hwnd, {T("compact.home.resume"), T("compact.home.resumeDetail"), T("fluent.dialog.resume")}) ||
            !IsWindow(ctx.hwnd) || !IsWindowEnabled(ctx.hwnd) || !ctx.ui.overlays.empty()) return;
        const auto now = ctx.app.snapshot();
        const auto fresh = current_state(ctx, now);
        if (fresh.revision == revision && fresh.offers(action) && fresh.checked_at == state.checked_at &&
            now.generation == snap.generation && now.mode == snap.mode && now.area == snap.area &&
            draft == ctx.app.draft_revision() && !ctx.pending_area(now) && !ctx.app.account_area_review_required() &&
            now.pause_reason == snap.pause_reason && !now.unsaved_changes && !now.holds.empty()) ctx.app.resume();
    }
    ctx.refresh();
}

void switch_auto(ViewContext& ctx, CompactRevision revision, bool checked) {
    const auto snap = ctx.app.snapshot();
    const auto state = current_state(ctx, snap);
    if (revision != state.revision || state.auto_checked != checked || !state.auto_enabled) return ctx.refresh();
    const bool review = ctx.ui.home_area_pending(snap) || ctx.app.account_area_review_required();
    if (!checked && (state.auto_needs_account || review)) {
        if (ctx.ui.home_form_suspended) return ctx.open(review ? "reviewAutomaticArea" : "account");
        offer_form(ctx, snap, revision, true);
    } else if (ctx.app.set_auto_login(!checked)) automatic_changed(ctx, !checked);
    ctx.refresh();
}

struct Control {
    Widget widget;
    float width;
};

float group_width(const std::vector<Control>& items) {
    float total = 0;
    for (const auto& item : items) total += (total ? kGap : 0) + item.width;
    return total;
}

void add_control(Builder& b, std::vector<Control>& group, std::string id, std::wstring label,
                 bool primary, std::function<void()> action, bool enabled = true) {
    Widget w;
    w.kind = Kind::button;
    w.control = CompactControl::button;
    w.button = primary ? ButtonStyle::primary : ButtonStyle::secondary;
    w.id = std::move(id);
    w.name = w.text = std::move(label);
    w.style = TextStyle::body;
    w.role = Role::button;
    w.action = std::move(action);
    w.enabled = enabled;
    w.focusable = true;
    w.radius = size::control_radius;
    const float width = natural_width(b, w.text, w.style) + 2 * size::button_pad;
    group.push_back({std::move(w), width});
}

void place_group(Builder& b, std::vector<Control>& group, float x, float right, float y, float h) {
    for (std::size_t start = 0; start < group.size();) {
        std::size_t end = start;
        float width = 0;
        while (end < group.size()) {
            const float next = width + (end > start ? kGap : 0) + group[end].width;
            if (end > start && next > right - x) break;
            width = std::min(right - x, next);
            ++end;
        }
        float left = right - width;
        for (auto i = start; i < end; ++i) {
            auto& item = group[i];
            item.widget.rect = D2D1::RectF(left, y, std::min(right, left + item.width), y + h);
            b.add(std::move(item.widget));
            left += item.width + kGap;
        }
        b.set_y(y + h);
        y += h + kGap;
        start = end;
    }
}

float control_height(Builder& b) {
    return std::max(kTarget, std::ceil(b.canvas().line_height(TextStyle::body)) + 8);
}

void panel_rule(Builder& b) {
    Widget w;
    w.kind = Kind::divider;
    w.rect = D2D1::RectF(0, b.y(), b.left() * 2 + b.width(), b.y() + 1);
    b.add(std::move(w));
}

void add_choice(Builder& b, ViewContext& ctx, const CompactAction& choice,
                const CompactRevision& revision, std::vector<Control>& items) {
    const auto& cmd = choice.action;
    const bool primary = cmd != "deny" && cmd != "once" && cmd != "cancel" && cmd != "cancelWiFi" &&
                         cmd != "teaching" && cmd != "dormitory" && cmd != "resume" && cmd != "guard" &&
                         (cmd != "searchWiFi" || items.empty()) &&
                         choice.action_label != "compact.state.continue" && choice.action_label != "compact.login.once";
    add_control(b, items, "home.action." + cmd, T(choice.action_label), primary,
                [&ctx, cmd, revision] { perform_home_action(ctx, cmd, revision); });
}

struct Footer {
    std::vector<Control> buttons;
    std::wstring automatic;
    float toggle_width = 0;
    float time_width = 0;
    float height = kTarget;

    float width() const { return std::max(time_width, group_width(buttons)) + toggle_width + 14; }
};

Footer measure_footer(Builder& b, ViewContext& ctx, const CompactStatus& state) {
    Footer f;
    f.automatic = T(state.auto_paused ? "compact.state.paused" : "compact.home.autoLogin");
    f.height = control_height(b);
    f.toggle_width = natural_width(b, f.automatic, TextStyle::body) + (state.auto_paused ? 0 : size::toggle_w + size::toggle_label_gap + 1);
    if (!state.asking) {
        for (const auto& choice : state.actions) {
            if (choice.action_label == "action.partialLogin" &&
                (state.headline == "compact.state.online" || state.headline == "compact.state.partial") &&
                !state.protected_online && !state.auto_paused) continue;
            add_choice(b, ctx, choice, state.revision, f.buttons);
        }
    }
    const bool alone = f.buttons.empty();
    const bool recheck = state.offers("verify") && state.action_label == "compact.state.recheck";
    if (alone || (!state.line.busy && state.refresh_enabled && !recheck && !state.offers("check") &&
                  !state.offers("complete") && !state.offers("cancel") && !state.offers("cancelWiFi"))) {
        const bool cancel = alone && state.cancel;
        const bool stop = cancel && ctx.ui.home_reduced_motion;
        Widget w;
        w.id = cancel ? "home.cancel" : "home.refresh";
        w.kind = cancel && !stop ? Kind::spinner : Kind::button;
        w.control = CompactControl::button;
        w.role = Role::button;
        w.button = ButtonStyle::plain;
        w.name = T(cancel ? "compact.home.stop" : "action.check");
        if (alone && state.checked_at) {
            w.text = state.elapsed;
            w.name += L"，" + F("connection.lastChecked", {{"time", clock_text(*state.checked_at)}});
        }
        w.icon = stop ? "stop" : "refresh";
        w.color = "textSecondary";
        w.style = TextStyle::caption;
        w.enabled = cancel || state.refresh_enabled;
        w.focusable = true;
        w.radius = size::control_radius;
        w.compact = true;
        w.action = [&ctx, rev = state.revision, cancel] {
            compact_check(ctx, rev, cancel, !cancel && !ctx.app.offline_smoke() && GetKeyState(VK_SHIFT) < 0);
        };
        constexpr float padding = 8, icon_gap = 8, icon = 14;
        // Reserve the elapsed label when choosing rows, without enlarging the icon's hit target.
        if (alone)
            f.time_width = natural_width(b, compact_elapsed(0., kReportFreshSeconds - 1), w.style) + 2 * padding + icon_gap + icon;
        const float width = w.text.empty() ? kTarget :
            natural_width(b, w.text, w.style) + 2 * padding + icon_gap + icon;
        f.buttons.insert(f.buttons.begin(), Control{std::move(w), width});
    }
    return f;
}

void place_footer(Builder& b, ViewContext& ctx, const CompactStatus& state, Footer& f, float x, float right, float y) {
    if (state.auto_paused) {
        const auto h = b.canvas().line_height(TextStyle::body);
        const float top = y + (f.height - h) / 2;
        text_at(b, D2D1::RectF(x, top, std::min(right, x + f.toggle_width), top + h),
                "home.paused", f.automatic, TextStyle::body, Role::text, true).color =
            state.line.position == motion::Position::connected ? "warning" : "textSecondary";
    } else {
        Widget w;
        w.id = "home.autoLogin";
        w.kind = Kind::toggle;
        w.control = CompactControl::switch_left;
        w.role = Role::toggle;
        w.focusable = true;
        w.name = w.text = f.automatic;
        w.detail = T("compact.home.autoLoginHint");
        w.style = TextStyle::body;
        w.enabled = state.auto_enabled;
        w.checked = state.auto_checked;
        w.action = [&ctx, rev = state.revision, checked = state.auto_checked] { switch_auto(ctx, rev, checked); };
        w.radius = size::control_radius;
        w.rect = D2D1::RectF(x, y, std::min(right, x + f.toggle_width), y + f.height);
        b.add(std::move(w));
    }
    if (f.width() > right - x) y += f.height + kGap;
    place_group(b, f.buttons, x, right, y, f.height);
}

float stations(Builder& b, ViewContext& ctx, const CompactStatus& state, bool expanded) {
    using motion::Position;
    const auto position = state.line.position;
    const auto style = TextStyle::caption;
    const float h = std::max(17.f, b.canvas().line_height(style));
    // Preserve the bottom margin as the station labels grow with the system font.
    const float names = std::max(size::names_height + size::names_gap,
                                 std::round(h) + size::line_below);
    const float clearance = size::line_below + (expanded ? std::round(h) + 10.f : names);
    if (state.line.history || position == Position::connected || position == Position::disconnected) return clearance;
    const float right = b.left() + b.width();
    const float center = b.left() + b.width() / 2;
    const auto campus = T("compact.home.campus");
    const auto network = state.network.empty() ? T("compact.panel.access") : state.network;
    const auto internet = T("compact.home.internet");
    // Measure both weights so selecting a station never shifts its neighbours.
    const auto label_width = [&](const std::wstring& label) {
        return std::max(natural_width(b, label, style), natural_width(b, label, TextStyle::caption_strong));
    };
    const float half = std::min(label_width(campus) / 2, b.width() / 6);
    const float available = std::max(1.f, b.width() / 2 - half - 8);
    const float label_top = b.y() + size::line_below;
    auto station = [&](std::string id, int index, const std::wstring& label, float x, float width) {
        const auto rect = D2D1::RectF(x, label_top, x + width, label_top + h);
        // The account form owns the lower pane. Its station labels cannot open details.
        if (ctx.ui.auto_login_prompt) {
            text_at(b, rect, std::move(id), label, style, Role::text, true);
            return;
        }
        auto& w = button(b, rect, std::move(id), label, [&ctx, index] { compact_station(ctx, index); });
        if (ctx.ui.advanced_network && ctx.ui.detail_station == index) {
            w.color = "textPrimary";
            w.style = TextStyle::caption_strong;
        }
        w.compact = natural_width(b, label, w.style) > width;
    };
    const auto tail = std::min(available, label_width(internet));
    station("home.station.network", 0, network, b.left(), std::min(available, label_width(network)));
    if (position != Position::uncertain || ctx.ui.advanced_network)
        station("home.station.campus", 1, campus, center - half, 2 * half);
    station("home.station.internet", 2, internet, right - tail, tail);
    b.gap(clearance);
    return clearance;
}

void notice_row(Builder& b, ViewContext& ctx) {
    const auto& ui = ctx.ui;
    const bool update = ui.update_available && !ui.update_version.empty() && !ui.update_dismissed;
    if (!update && ui.copied == "home.update.dismissFailed") {
        panel_rule(b);
        b.gap(6);
        b.text(T("update.dismissSessionOnly"), TextStyle::caption, "warning", Role::status, "home.update.feedback");
        b.gap(6);
        return;
    }
    if (!update && !ui.home_taskbar_hint) return;
    panel_rule(b);
    const auto title = update ? F("compact.home.update", {{"version", win::narrow(ui.update_version)}})
                              : T("compact.panel.taskbar");
    const auto view = T(update ? "compact.panel.update" : "compact.panel.taskbarGo");
    const float right = b.left() + b.width() + 8;
    const float link = right - kTarget - 8 - std::max(kTarget, natural_width(b, view, TextStyle::caption));
    const float title_width = std::max(1.0f, link - 6 - b.left());
    const auto title_h = b.measure_text(title, TextStyle::caption, title_width).height;
    const float h = std::max(40.f, title_h + 8);
    const float cy = b.y() + h / 2;
    const std::string prefix = update ? "home.update" : "home.taskbar";
    text_at(b, D2D1::RectF(b.left(), cy - title_h / 2, b.left() + title_width, cy + title_h / 2),
            prefix, title, TextStyle::caption).color = "textPrimary";
    const auto handle = [&ctx, update, version = ui.update_version, offer = ui.update_offer_id](bool open) {
        auto& now = ctx.ui;
        if (!now.overlays.empty() || now.advanced_network || now.page != Page::connection || now.auto_login_prompt) return;
        if (update) {
            if (!now.update_checking && now.update_available && !now.update_dismissed &&
                now.update_version == version && now.update_offer_id == offer)
                ctx.open(open ? "updates" : "dismissUpdate");
        } else if (now.home_taskbar_hint && (!now.update_available || now.update_dismissed)) {
            now.home_taskbar_hint = false;
            if (open) ctx.open("taskbarSettings");
            ctx.refresh();
        }
    };
    const bool enabled = !update || !ui.update_checking;
    auto& open = button(b, D2D1::RectF(link, b.y(), right - kTarget - 8, b.y() + h), prefix + ".view",
                        view, [handle] { handle(true); }, enabled, ButtonStyle::link);
    open.style = TextStyle::caption;
    open.name = view + L"，" + title;
    button(b, D2D1::RectF(right - kTarget, cy - 16, right, cy + 16), prefix + ".dismiss",
           T(update ? "compact.home.dismiss" : "compact.panel.dismissTaskbar"),
           [handle] { handle(false); }, enabled, ButtonStyle::plain, "x");
    b.gap(h);
}

void account_field(Builder& b, const char* id, const char* label, bool password) {
    Widget w;
    w.kind = Kind::field;
    w.role = Role::field;
    w.compact = true;
    w.focusable = true;
    w.radius = size::control_radius;
    w.name = T(label);
    w.id = id;
    // Match the native EDIT cues when the empty fields are drawn before the controls appear.
    w.detail = w.id == "account.account" ? T("dashboard.accountPlaceholder") : w.name;
    w.secret = password;
    const auto height = control_height(b);
    w.rect = D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y() + height);
    b.add(std::move(w));
    b.gap(height);
}

// Balance wrapping without truncating the network name or moving the actions below.
void prompt_heading(Builder& b, const std::wstring& text, const std::wstring& network, const char* id) {
    constexpr auto style = TextStyle::body_strong;
    const float height = b.text(text, style, "textPrimary", Role::heading, id);
    const float line = b.canvas().line_height(style);
    if (height <= line + 1 || height > 3 * line + 1 || text.find(L'\n') != text.npos) return;
    const float lines = height > 2 * line + 1 ? 3.f : 2.f;
    const float average = b.measure_text(text, style, 10000).width / lines;
    // Leave room for the quoted name even when it is longer than the average line.
    const float minimum = !network.empty() && text.find(network) != text.npos
        ? b.measure_text(network, style, 10000).width + 2 * b.canvas().font_metrics(style).size : 0.f;
    for (const float ratio : {1.1f, 1.25f, 1.4f, 1.6f}) {
        const float width = std::ceil(std::max(minimum, average * ratio));
        if (width <= 0 || width >= b.width()) return;
        const auto measured = b.measure_text(text, style, width);
        if (measured.width > width || std::abs(measured.height - height) > .01f) continue;
        b.scene().widgets.back().rect.right = b.left() + width;
        return;
    }
}

void form(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const CompactStatus& state) {
    const bool setup = ctx.ui.home_enable_after_save;
    const FormRevision editing{ctx.ui.home_form_generation, ctx.app.draft_revision(), ctx.ui.home_form_area};
    const bool editable = !snap.busy && !snap.read_only && !snap.sleeping;
    const bool area_changed = ctx.ui.home_area_pending(snap);
    const bool read_failed = ctx.app.credential_read_failed();
    const bool first = setup && !snap.has_saved && !read_failed && !area_changed && !ctx.app.account_area_review_required() &&
                       state.line.position == motion::Position::connected && !state.system_only;
    const auto draft_area = ctx.ui.home_form_area;
    const float height = control_height(b);
    const float right = b.left() + b.width();
    panel_rule(b);
    b.gap(11);
    const auto title = first ? (state.network.empty() ? T("compact.home.setup") :
                            F("compact.panel.setup", {{"name", win::narrow(state.network)}}))
                             : T(snap.can_login_and_remember && state.offers("loginForm") ?
                                 "compact.login.title" : "compact.panel.check");
    prompt_heading(b, title, state.network, "account.formTitle");
    b.gap(8);
    account_field(b, "account.account", "account.accountLabel", false);
    b.gap(8);
    account_field(b, "account.password", "account.passwordLabel", first || !ctx.ui.show_password);
    if (!first) {
        constexpr auto pad = size::field_action_padding;
        button(b, D2D1::RectF(right - pad - size::field_action, b.y() - height + pad, right - pad, b.y() - pad), "account.show",
               T(ctx.ui.show_password ? "action.hidePassword" : "action.showPassword"),
               [&ctx, editing, shown = ctx.ui.show_password] {
                if (!editing.active(ctx) || shown != ctx.ui.show_password) return;
                if (!shown && !ctx.app.offline_smoke() && (!IsWindowVisible(ctx.hwnd) ||
                    !IsWindowEnabled(ctx.hwnd) || GetForegroundWindow() != ctx.hwnd)) return;
                ctx.ui.show_password = !shown;
                ctx.refresh();
            }, true, ButtonStyle::plain, ctx.ui.show_password ? "eye-off" : "eye");
        b.gap(8);
        const auto area = draft_area == CampusArea::automatic ? T("compact.panel.auto") :
                          T("area." + std::string(to_string(draft_area)) + ".title");
        const auto label = T("compact.panel.area");
        const float picker = std::min(b.width(), std::max(75.f, natural_width(b, area, TextStyle::body) + size::combo_padding));
        const auto label_h = b.canvas().line_height(TextStyle::body);
        if (natural_width(b, label, TextStyle::body) + picker + kGap > b.width()) {
            b.text(label, TextStyle::body, "textPrimary");
            b.gap(4);
        } else {
            const auto top = b.y() + (height - label_h) / 2;
            text_at(b, D2D1::RectF(b.left(), top, right - picker - 4, top + label_h), "account.areaLabel",
                    label, TextStyle::body).color = "textPrimary";
        }
        auto& select = button(b, D2D1::RectF(right - picker, b.y(), right, b.y() + height), "guard.area",
                              label + L"，" + area, [&ctx, editing, draft_area] {
                if (!editing.active(ctx)) return;
                const CampusArea areas[]{CampusArea::automatic, CampusArea::teaching, CampusArea::dormitory};
                HMENU menu = CreatePopupMenu();
                if (!menu) return;
                for (UINT i = 0; i != 3; ++i) {
                    const auto name = T("area." + std::string(to_string(areas[i])) + ".title");
                    AppendMenuW(menu, MF_STRING | (areas[i] == draft_area ? MF_CHECKED : MF_UNCHECKED), i + 1, name.c_str());
                }
                POINT point{};
                RECT window{};
                GetWindowRect(ctx.hwnd, &window);
                if (!GetCursorPos(&point) || !PtInRect(&window, point)) point = {window.left + 80, window.top + 160};
                const auto item = popup_menu(ctx.hwnd, menu, TPM_RETURNCMD | TPM_NONOTIFY, point);
                DestroyMenu(menu);
                if (item < 1 || item > 3 || !editing.active(ctx)) return;
                ctx.ui.home_form_area = areas[item - 1];
                ctx.ui.account_feedback.clear();
                ctx.refresh();
            }, editable && ctx.app.settings_writable());
        select.control = CompactControl::combo;
        select.style = TextStyle::body;
        select.text = area;
        b.gap(height);
    }
    b.gap(10);
    const bool dormitory = draft_area == CampusArea::dormitory ||
                           (draft_area == CampusArea::automatic && !area_changed && snap.dormitory_required);
    if (dormitory)
        b.text(T("compact.home.insecure"), TextStyle::caption, "warning", Role::text, "account.insecure");

    if (read_failed) {
        b.text(T("settings.account.readFailed"), TextStyle::caption, "danger", Role::status, "account.feedback");
    } else if (!ctx.ui.account_feedback.empty() && ctx.ui.account_feedback != state.detail) {
        const auto key = ctx.ui.account_feedback == "account.saveFailed" ?
            (snap.has_saved ? "compact.home.updateFailed" : "compact.home.saveFailed") : ctx.ui.account_feedback;
        b.text(T(key), TextStyle::caption, "danger", Role::status, "account.feedback");
    } else if (ctx.app.account_area_review_required()) {
        if (state.detail != "compact.home.reviewArea")
            b.text(T("compact.home.reviewArea"), TextStyle::caption, "warning", Role::status, "account.feedback");
    } else if (!setup && area_changed)
        b.text(T("compact.home.areaChanged"), TextStyle::caption, "textSecondary");

    if (read_failed || dormitory || !ctx.ui.account_feedback.empty() || area_changed ||
        ctx.app.account_area_review_required()) b.gap(8);
    std::vector<Control> actions;
    add_control(b, actions, setup ? "account.later" : "account.cancel", T(setup ? "compact.panel.later" : "action.cancel"),
                false, [&ctx, setup, editing] {
        if (!editing.active(ctx)) return;
        if (setup && compact_defer_account_edits(ctx)) return ctx.refresh();
        if (!setup && !ctx.ui.home_form_had_draft) ctx.app.discard_draft();
        if (setup) ctx.app.dismiss_account_offer();
        ctx.ui.finish_home_area();
        dismiss_form(ctx);
        ctx.refresh();
    });
    const bool can_save = !read_failed && editable && snap.draft_complete && (!area_changed || ctx.app.settings_writable()) &&
                          (area_changed || snap.unsaved_changes || !snap.has_saved || ctx.app.account_area_review_required());
    const bool remember = snap.can_login_and_remember && !area_changed && !ctx.pending_area(snap) &&
                          snap.last_report && !snap.last_report->online();
    const bool once = (!setup || remember) && !ctx.app.account_area_review_required() &&
                      (state.offers("loginForm") || state.offers("login"));
    if (!first)
        add_control(b, actions, "account.save", T(remember && once ? "compact.login.save" : "action.save"), !setup && !once,
                    [&ctx, editing, rev = state.revision] { apply_form(ctx, editing, rev, false); }, can_save);
    if (setup) {
        add_control(b, actions, "account.enable", T("compact.panel.enable"), true,
                    [&ctx, editing, rev = state.revision] { apply_form(ctx, editing, rev, false, true); },
                    !read_failed && editable && snap.draft_complete && ctx.app.settings_writable());
    }
    if (once && remember) {
        for (auto& item : actions) item.width = std::max(64.f, item.width);
        place_group(b, actions, b.left(), right, b.y(), height);
        actions.clear();
        b.gap(10);
        b.text(T("compact.login.hint"), TextStyle::caption, "textSecondary");
        b.gap(6);
    }
    if (once) {
        const bool ready = !area_changed && compact_can_login_once(snap, state);
        add_control(b, actions, "account.loginOnce", T(remember ? "compact.login.once" : "compact.panel.login"), !remember,
                    [&ctx, editing, rev = state.revision] { apply_form(ctx, editing, rev, true); }, ready);
        if (remember) {
            add_control(b, actions, "account.loginRemember", T("compact.login.remember"), true,
                        [&ctx, editing, rev = state.revision] { apply_form(ctx, editing, rev, true, false, true); }, ready);
        } else actions.back().widget.name = T("action.loginOnce");
    }
    for (auto& action : actions) action.width = std::max(64.f, action.width);
    if (first) {
        std::swap(actions.front(), actions.back());
        const auto hint = T("compact.panel.saveHint");
        const float available = b.width() - group_width(actions) - kGap;
        if (natural_width(b, hint, TextStyle::caption) > available) {
            b.text(hint, TextStyle::caption, "textSecondary");
            b.gap(6);
        } else {
            const auto top = b.y() + (height - b.canvas().line_height(TextStyle::caption)) / 2;
            text_at(b, D2D1::RectF(b.left(), top, b.left() + available, b.y() + height),
                    "account.store", hint, TextStyle::caption);
        }
    } else if (!(once && remember) && group_width(actions) <= b.width()) {
        auto& cancel = actions.front();
        cancel.widget.rect = D2D1::RectF(b.left(), b.y(), b.left() + cancel.width, b.y() + height);
        b.add(std::move(cancel.widget));
        actions.erase(actions.begin());
    }
    place_group(b, actions, b.left(), right, b.y(), height);
    b.gap(13);
}

float detached_title_top(Canvas& canvas, float width, float bar, std::wstring_view headline) {
    const float available = width - 3 * size::caption_button_width - kInset - 8;
    const auto title = canvas.measure(headline, TextStyle::panel_title, 10000);
    if (title.width > available || width >= kSplit) return bar + size::header_top_window;
    return std::max(size::header_top, bar - 9.f);
}

float window_caption_height(const Canvas& canvas) {
    return std::max(32.f, std::ceil(canvas.line_height(TextStyle::caption)) + 8.f);
}

bool wide_layout(const UiState& ui, float width) {
    return width >= kSplit && !ui.anchored && !ui.auto_login_prompt;
}

bool show_login_warning(const EngineSnapshot& snap, const CompactStatus& state) {
    return snap.dormitory_required && (state.offers("once") || state.offers("login"));
}

}

void compact_review_pending_area(ViewContext& ctx, bool enable) {
    const auto snap = ctx.app.snapshot();
    if ((!ctx.ui.home_area_pending(snap) && !ctx.app.account_area_review_required()) ||
        ctx.ui.auto_login_prompt || ctx.ui.home_form_suspended || !ctx.ui.overlays.empty()) return;
    const auto revision = current_state(ctx, snap).revision;
    if (enable) switch_auto(ctx, revision, false);
    else {
        offer_form(ctx, snap, revision, false);
        ctx.refresh();
    }
}

void compact_login(ViewContext& ctx, AppController::LoginOrigin origin) {
    if (ctx.ui.auto_login_prompt || !ctx.ui.overlays.empty()) return;
    const auto state = current_state(ctx, ctx.app.snapshot());
    if (state.offers("login")) perform_home_action(ctx, "login", state.revision, origin);
    else if (state.offers("loginForm")) perform_home_action(ctx, "loginForm", state.revision);
    else ctx.refresh();
}

void compact_resume(ViewContext& ctx) {
    const auto state = current_state(ctx, ctx.app.snapshot());
    if (state.offers("resume")) perform_home_action(ctx, "resume", state.revision);
}

void compact_release_tls(ViewContext& ctx) {
    const auto eligible = [&] {
        return !ctx.app.offline_smoke() && ctx.ui.overlays.empty() && IsWindow(ctx.hwnd) &&
               IsWindowVisible(ctx.hwnd) && IsWindowEnabled(ctx.hwnd);
    };
    if (!eligible()) return;
    const auto snap = ctx.app.snapshot();
    if (snap.unsaved_changes || !snap.can_release_tls) return;
    if (ctx.pending_area(snap) || ctx.app.account_area_review_required()) return ctx.open("reviewPanelArea");
    const auto state = current_state(ctx, snap);
    const auto draft = ctx.app.draft_revision();
    if (!confirm_dialog(ctx.hwnd, {T("compact.state.releaseTLS"), T("compact.state.releaseTLSConfirm"), T("fluent.dialog.release")}) || !eligible()) return;
    const auto now = ctx.app.snapshot();
    const auto fresh = current_state(ctx, now);
    if (now.can_release_tls && !now.unsaved_changes && draft == ctx.app.draft_revision() &&
        !ctx.pending_area(now) && !ctx.app.account_area_review_required() &&
        state.revision == fresh.revision && state.checked_at == fresh.checked_at) ctx.app.release_tls_hold(snap);
    ctx.refresh();
}

int compact_detach_inset(Canvas& canvas, const Scene& scene, float width) {
    const auto* title = scene.find("status.headline");
    const float bar = window_caption_height(canvas);
    const float top = title ? detached_title_top(canvas, width, bar, title->text) : bar + size::header_top_window;
    return static_cast<int>(top - size::header_top);
}

void build_compact_toolbar(Builder& b, ViewContext& ctx, const EngineSnapshot& snap,
                           const status::Presentation& presentation) {
    auto& ui = ctx.ui;
    if (ui.home_form_suspended && ui.auto_login_prompt) dismiss_form(ctx);
    if (ui.auto_login_prompt && !ui.home_area_current(snap)) ui.begin_home_area(snap);
    if (!ui.auto_login_prompt && !ui.home_area_pending(snap)) ui.finish_home_area();
    const auto declined = ui.declined_prompt(snap, ctx.app);
    ui.home_presentation = compact_status(ctx.app, snap, presentation, AppController::wall_now(), declined);
    auto& state = *ui.home_presentation;
    if (!ui.home_form_offered && !ui.home_form_suspended && !ui.auto_login_prompt && !ui.tutorial_visible && ui.overlays.empty() &&
        ui.page == Page::connection && !ui.advanced_network && !snap.busy && !state.line.busy && !snap.has_saved &&
        !snap.unsaved_changes && !snap.read_only && state.checked_at && state.line.position == motion::Position::connected &&
        ctx.app.should_offer_account()) offer_form(ctx, snap, state.revision, true);

    const float left = kInset;
    const auto style = TextStyle::caption;
    const auto enabled = ui.overlays.empty();
    const float line = std::max(17.f, b.canvas().line_height(style));
    const float bar = ui.anchored ? 0.f : window_caption_height(b.canvas());
    if (!ui.anchored) {
        const auto caption = [&](float x, const char* id, const char* name, const char* glyph, const char* command) {
            button(b, D2D1::RectF(x, 0, x + size::caption_button_width, bar - 1), id, T(name),
                   [&ctx, command] {
                       if (!ctx.ui.anchored && ctx.ui.overlays.empty()) ctx.open(command);
                   }, enabled, ButtonStyle::plain, glyph).group = "caption";
        };
        caption(b.width() - 138, "compact.minimize", "compact.panel.minimize", "minus", "minimizeWindow");
        caption(b.width() - 92, "compact.maximize", ui.maximized ? "compact.panel.restore" : "compact.panel.maximize",
                ui.maximized ? "window-restore" : "window-maximize", "maximizeWindow");
        caption(b.width() - 46, "compact.close", "action.close", "x", "closeWindow");
    }
    const double now = AppController::wall_now();
    const bool wide = wide_layout(ui, b.width());
    const auto headline = T(state.headline);
    const float top = ui.anchored ? size::header_top : detached_title_top(b.canvas(), b.width(), bar, headline);
    const float more_x = b.width() - size::more_right - size::icon_button;
    float right = more_x - 6;
    auto footer = wide ? measure_footer(b, ctx, state) : Footer{};
    ui.home_inline_footer = wide && !show_login_warning(snap, state) && footer.width() + 200 <= right - left;
    if (ui.home_inline_footer) right -= footer.width() + 14;

    const auto heading = TextStyle::panel_title;
    const float title_h = std::max(28.f, b.measure_text(headline, heading, right - left).height);
    text_at(b, D2D1::RectF(left, top, right, top + title_h), "status.headline", headline, heading, Role::status);
    std::wstring subtitle = state.subtitle;
    if (state.headline == "status.checking.headline" && ui.home_changed_epoch == snap.epoch &&
        ui.home_changed_until > now && !state.network.empty()) {
        subtitle = F("compact.state.justChanged", {{"name", win::narrow(state.network)}});
    } else if (state.headline == "compact.state.online" && subtitle == state.network && !state.asking &&
               (declined != snap.epoch || !state.auto_checked || snap.trusted || snap.remembered) &&
               (!ui.home_recovery_id || (!snap.busy && !state.system_only && snap.completed_automatic_id == *ui.home_recovery_id)) &&
               !state.auto_paused && !state.dual && !state.protected_online && !ui.home_feedback.empty() &&
               ui.home_feedback_epoch == snap.epoch && ui.home_feedback_until > now) {
        subtitle = ui.home_feedback;
    }
    const bool has_secondary = (state.dual || !state.secondary.empty()) && !ui.auto_login_prompt;
    const float natural = b.measure_text(subtitle, style, right - left).height;
    const float limit = has_secondary ? line : 2 * line;
    const bool truncate = natural > limit + .5f;
    const float subtitle_h = std::clamp(natural, line, limit);
    float bottom = top + title_h + subtitle_h;
    auto& network = text_at(b, D2D1::RectF(left, top + title_h, right, bottom), "home.networkName",
                            subtitle, style, Role::text, truncate && has_secondary);
    if (truncate && !has_secondary) {
        std::size_t low = 0, high = subtitle.size();
        while (low < high) {
            const auto n = low + (high - low + 1) / 2;
            if (b.measure_text(subtitle.substr(0, n) + L"\u2026", style, right - left).height <= limit + .5f)
                low = n;
            else high = n - 1;
        }
        if (low && IS_HIGH_SURROGATE(subtitle[low - 1])) --low;
        network.text = subtitle.substr(0, low) + L"\u2026";
    }
    if (has_secondary) {
        const auto name = state.secondary.empty() ? T("compact.home.directFailed") : state.secondary;
        const float width = std::min(right - left, natural_width(b, name, style) + 17);
        auto& w = button(b, D2D1::RectF(left, bottom, left + width, bottom + line), "home.directFailed",
                         name, [&ctx, station = compact_initial_station(state, snap)] {
                             auto& current = ctx.ui;
                             if (current.auto_login_prompt || !current.overlays.empty()) return;
                             current.home_focus = station == 0 ? "network.station.access" : "network.station.campus";
                             if (!current.was_showing_details) return ctx.open("network." + std::to_string(station));
                             current.detail_station = station;
                             ctx.refresh();
                         }, enabled, ButtonStyle::plain, "chevron-right");
        w.text = name;
        w.compact = true;
        w.color = "textPrimary";
        bottom += line;
    }
    const auto center = std::round((top + bottom) / 2);
    if (ui.home_inline_footer)
        place_footer(b, ctx, state, footer, right + 14, more_x - 6, center - footer.height / 2);
    const auto more_y = ui.anchored ? size::more_top : ui.home_inline_footer ? center - size::icon_button / 2 :
                        bar + (size::more_top_window - size::titlebar);
    button(b, D2D1::RectF(more_x, more_y, more_x + size::icon_button, more_y + size::icon_button), "compact.more", T("compact.home.more"),
           [&ctx] { ctx.open("more"); }, enabled, ButtonStyle::plain, "more");
    if (ui.update_available && !ui.update_dismissed) {
        Widget marker;
        marker.kind = Kind::panel;
        marker.fill = "accent";
        marker.radius = 3;
        marker.group = "moreBadge";
        marker.rect = D2D1::RectF(more_x + 21, more_y + 5, more_x + 27, more_y + 11);
        b.add(std::move(marker));
    }
    ui.caption_width = 0;
    ui.toolbar_height = std::round(bottom + size::line_gap);
    ui.caption_height = ui.anchored ? ui.toolbar_height : bar;
    b.set_y(ui.toolbar_height);
}

namespace {

void home_controls(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const CompactStatus& state) {
    auto& ui = ctx.ui;
    auto signal = state.line;
    signal.details = ui.advanced_network && !ui.auto_login_prompt && !signal.history;
    signal.station = signal.details ? ui.detail_station : -1;
    auto& line = add_signal_line(b, signal);
    if (!state.line.history) {
        line.role = Role::button;
        line.name = T("action.check");
        line.focusable = true;
        line.enabled = state.refresh_enabled && !state.cancel;
        line.action = [&ctx, rev = state.revision] {
            compact_check(ctx, rev, false, !ctx.app.offline_smoke() && GetKeyState(VK_SHIFT) < 0);
        };
    }
    auto& scene = b.scene();
    const auto first_label = scene.widgets.size();
    if (state.line.history) build_history_axis(b, ui, b.y() - b.canvas().line_height(TextStyle::caption));
    const float full = stations(b, ctx, state, ui.advanced_network || ui.page == Page::records || ui.auto_login_prompt || state.asking);
    const auto first_control = scene.widgets.size();
    const bool inline_home = ui.home_inline_footer && !ui.advanced_network && ui.page == Page::connection && !state.asking;
    const float rest = state.line.history ? size::line_below_history : inline_home ? kGap : size::line_below;
    if (first_label == first_control || state.line.history) b.gap(rest);
    const float clearance = full - rest;
    if (ui.auto_login_prompt) return form(b, ctx, snap, state);
    if (state.line.history || ui.advanced_network || ui.page == Page::records) return;
    if (show_login_warning(snap, state)) {
        b.text(T("compact.home.insecure"), TextStyle::caption, "warning", Role::text, "home.insecure");
        b.gap(kGap);
    }
    const bool area_pending = ui.home_area_pending(snap);
    if ((area_pending || snap.unsaved_changes) && !state.offers("loginForm") && !state.offers("update") &&
        !snap.read_only && !ui.home_form_suspended && !ui.tutorial_visible && !ui.advanced_network &&
        ui.page == Page::connection && ui.overlays.empty()) {
        b.gap(kGap);
        const auto label = T(area_pending ? "compact.home.continueArea" : "compact.home.continueAccount");
        const auto h = std::max(kTarget, b.measure_text(label, TextStyle::caption, b.width()).height + 6);
        const auto draft = ctx.app.draft_revision();
        auto& reopen = button(b, D2D1::RectF(b.left(), b.y(), b.left() + b.width(), b.y() + h),
                              "home.accountDraft", label, [&ctx, generation = ui.home_form_generation, rev = state.revision,
                                                           draft, area = ui.home_form_area, area_pending] {
            const auto now = ctx.app.snapshot();
            const auto& current = ctx.ui;
            if (now.read_only || current.auto_login_prompt || current.home_form_suspended || current.tutorial_visible ||
                !current.overlays.empty() || current.page != Page::connection || current.advanced_network ||
                current.home_form_generation != generation || ctx.app.draft_revision() != draft ||
                current.home_form_area != area || current.home_area_pending(now) != area_pending ||
                (!area_pending && !now.unsaved_changes)) return ctx.refresh();
            const auto active = current_state(ctx, now);
            if (active.revision != rev || active.offers("loginForm") || active.offers("update")) return ctx.refresh();
            offer_form(ctx, now, rev, ctx.app.should_offer_account() && !ctx.app.credential_read_failed());
            ctx.refresh();
        });
        reopen.color = "accent";
        b.gap(h);
    }
    if (state.asking) {
        panel_rule(b);
        b.gap(11);
        prompt_heading(b, state.question, state.network, "home.question");
        b.gap(2);
        b.text(state.explanation, TextStyle::caption, "textSecondary", Role::text, "home.explanation");
        b.gap(10);
        std::vector<Control> actions;
        for (const auto& choice : state.actions) add_choice(b, ctx, choice, state.revision, actions);
        place_group(b, actions, b.left(), b.left() + b.width(), b.y(), control_height(b));
        b.gap(13);
    } else notice_row(b, ctx);
    if (!state.asking && !ui.home_inline_footer && !ui.home_reduced_motion && ui.page == Page::connection && !ui.advanced_network &&
        !ui.tutorial_visible && ui.overlays.empty() && !scene.layers.front().scroll) {
        auto& group = scene.compact_stations;
        const auto& previous = scene.previous_stations;
        group = {first_label, first_control, scene.widgets.size(), clearance, b.y(), b.width()};
        group.transitioning = previous.end && previous.width == group.width && previous.clearance == clearance &&
            (previous.transitioning || (first_label < first_control) != (previous.first_label < previous.first_control));
    }
}

}

void finish_compact_home(Builder& b, ViewContext& ctx, const EngineSnapshot&) {
    const auto& ui = ctx.ui;
    if (!ui.home_presentation || ui.auto_login_prompt || ui.home_inline_footer) return;
    const auto& state = *ui.home_presentation;
    auto& scene = b.scene();
    auto& pane = scene.layers.front();
    const bool expanded = ui.advanced_network || ui.page == Page::records || state.asking;
    auto footer = measure_footer(b, ctx, state);
    const float bottom = pane.viewport.bottom;
    const auto first = scene.widgets.size();
    Builder tail(scene, b.canvas(), 0, b.left(), b.width(), b.y(), false);
    // 补偿刷新按钮的内边距，使图标与底栏右侧对齐。
    const bool plain = footer.buttons.size() == 1 && footer.buttons.front().widget.button == ButtonStyle::plain;
    place_footer(tail, ctx, state, footer, b.left(), b.left() + b.width() + size::pad - size::bar_right + (plain ? 4.f : 0.f), b.y() + (size::bar_height - size::control_height) / 2);
    const float height = std::round(tail.y() + (size::bar_height - size::control_height) / 2 - b.y());
    const bool pinned = scene.right_pane || bottom - height - pane.viewport.top >= (expanded ? 72.f : 44.f);
    if (!pinned) {
        for (auto i = first; i < scene.widgets.size(); ++i) scene.widgets[i].scrolls = true;
        b.gap(height);
        return;
    }
    for (auto i = first; i < scene.widgets.size(); ++i) {
        auto& rect = scene.widgets[i].rect;
        rect.top += bottom - height - b.y();
        rect.bottom += bottom - height - b.y();
    }
    scene.compact_footer_height = height;
    scene.compact_footer_bottom = bottom;
    scene.compact_footer_begin = first;
    scene.compact_footer_end = scene.widgets.size();
    pane.viewport.bottom = bottom - height;
    if (scene.right_pane) scene.right_pane->viewport.bottom = pane.viewport.bottom;
}

void fit_compact_station_group(Scene& scene, float height, bool animating) {
    if (scene.compact_footer_height && scene.compact_footer_end <= scene.widgets.size()) {
        for (auto i = scene.compact_footer_begin; i < scene.compact_footer_end; ++i) {
            auto& r = scene.widgets[i].rect;
            r.top += height - scene.compact_footer_bottom;
            r.bottom += height - scene.compact_footer_bottom;
        }
        scene.compact_footer_bottom = height;
        auto& viewport = scene.layers.front().viewport;
        viewport.bottom = std::max(viewport.top, height - scene.compact_footer_height);
        if (scene.right_pane) scene.right_pane->viewport.bottom = viewport.bottom;
    }
    auto& group = scene.compact_stations;
    if (!group.end || group.end > scene.widgets.size() || scene.top_layer() != 0 || scene.right_pane) return;
    auto& page = scene.layers.front();
    const bool labels = group.first_label < group.first_control;
    const auto full = group.bottom + scene.compact_footer_height;
    const auto target = std::max(static_cast<float>(CompactWindow::min_height), full);
    if (!animating || page.scroll > 0) group.transitioning = false;
    const float offset = !group.transitioning ? 0.f :
        labels ? std::clamp(height - full, -group.clearance, 0.f) :
                 std::clamp(height - target, 0.f, group.clearance);
    if (offset == group.offset) return;
    if (scene.station_origins.empty()) {
        group.content_height = page.content_height;
        scene.station_origins.reserve(group.end - group.first_label);
        for (auto i = group.first_label; i < group.end; ++i) scene.station_origins.push_back(scene.widgets[i].rect);
    }
    // Never expose a partial line or leave a pointer target at a previous frame's position.
    const bool hide = labels && offset < -5;
    if (hide != group.hidden) {
        for (auto i = group.first_label; i < group.first_control; ++i) {
            auto& w = scene.widgets[i];
            w.kind = hide ? Kind::panel : Kind::button;
            w.control = hide ? CompactControl::none : CompactControl::button;
            w.role = hide ? Role::none : Role::button;
            w.enabled = w.focusable = !hide;
            w.rect = scene.station_origins[i - group.first_label];
            if (hide) w.rect.bottom = w.rect.top;
        }
        group.hidden = hide;
    }
    for (auto i = group.first_control; i < group.end; ++i) {
        auto& rect = scene.widgets[i].rect;
        rect = scene.station_origins[i - group.first_label];
        rect.top += offset;
        rect.bottom += offset;
    }
    page.content_height = group.content_height + offset;
    group.offset = offset;
}

CompactPanes build_compact_home(Builder& b, ViewContext& ctx, const EngineSnapshot& snap,
                                const status::Presentation& presentation) {
    auto& ui = ctx.ui;
    auto& scene = b.scene();
    scene.compact_stations = {};
    scene.station_origins.clear();
    if (!ui.home_presentation)
        ui.home_presentation = compact_status(ctx.app, snap, presentation, AppController::wall_now(), ui.declined_prompt(snap, ctx.app));
    auto& state = *ui.home_presentation;
    const bool records = ui.page == Page::records;
    if (ui.auto_login_prompt || (!records && !ui.advanced_network)) {
        ui.set_history_hover();
        home_controls(b, ctx, snap, state);
        return {};
    }
    const bool can_split = !ui.tutorial_visible && wide_layout(ui, b.width() + 2 * kInset);
    const auto start = b.y();
    const auto first = scene.widgets.size();
    const auto live = state.line;
    state.line.width = b.left() * 2 + b.width();
    const auto preview = records || can_split ? configure_history_line(ctx, state.line) : std::wstring{};
    home_controls(b, ctx, snap, state);
    panel_rule(b);
    b.gap(1);
    // Use one threshold for both resize directions. A live line can be taller
    // than the timeline because it may also have station labels.
    {
        const auto controls = ui.home_inline_footer ? 0.f : control_height(b) + 20;
        scene.compact_fixed_header_min = b.y() + 72 + controls;
    }
    const bool fixed = scene.layers.front().viewport.bottom >= scene.compact_fixed_header_min;
    const bool split = can_split && fixed;
    const bool history = records || split;
    if (!history) {
        ui.set_history_hover();
        if (can_split) {
            scene.widgets.resize(first);
            b.set_y(start);
            state.line = live;
            home_controls(b, ctx, snap, state);
            panel_rule(b);
            b.gap(1);
        }
    } else if (!preview.empty()) {
        for (auto& widget : scene.widgets) {
            if (widget.id != "home.networkName") continue;
            widget.name = widget.text = preview;
            widget.compact = true;
            break;
        }
        std::erase_if(scene.widgets, [](const Widget& w) { return w.id == "home.directFailed"; });
    }
    return {fixed, history, split || !records};
}

}
