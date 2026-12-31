#include "views.hpp"
#include "szu_design.hpp"
#include "compact_home.hpp"
#include "compact_about.hpp"
#include "compact_history.hpp"
#include "compact_settings.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <cmath>
#ifdef SZU_VIEW_TESTING
#include "menu_flyout.hpp"
#include "record_feedback.hpp"
#include <map>
#include <set>
#include <unordered_map>
#include <shellapi.h>
#endif

#include "shared_copy.hpp"
#include "shared_tokens.hpp"

namespace szu::app {

const Link kOfficialLinks[11] = {
    {"nc", "https://www1.szu.edu.cn/nc/"},
    {"download", "https://www1.szu.edu.cn/nc/view.asp?id=64"},
    {"contact", "https://www1.szu.edu.cn/nc/view.asp?id=177"},
    {"identity", "https://www1.szu.edu.cn/v.asp?id=191"},
    {"activation", "https://authserver.szu.edu.cn/retrieve-password/accountActivation/index.html"},
    {"forgot", "https://authserver.szu.edu.cn/retrieve-password/retrievePassword/index.html"},
    {"self", "https://self.szu.edu.cn/self/nav_login"},
    {"teachingGuide", "https://www1.szu.edu.cn/nc/view.asp?id=641"},
    {"library", "https://www.lib.szu.edu.cn/space-and-facilities/wlan"},
    {"dormAccount", "https://www1.szu.edu.cn/nc/view.asp?id=249"},
    {"dormFAQ", "https://www1.szu.edu.cn/nc/view.asp?id=241"},
};

std::string U(std::string_view key) { return std::string(copy::text(key)); }
std::wstring T(std::string_view key) { return win::widen(copy::text(key)); }
std::wstring F(std::string_view key, const std::vector<std::pair<std::string_view, std::string>>& values) {
    return win::widen(copy::format(key, values));
}

std::string clock_text(double unix_seconds, bool with_date) {
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm local{};
    localtime_s(&local, &t);
    char buffer[32];
    std::strftime(buffer, sizeof buffer, with_date ? "%m-%d %H:%M" : "%H:%M", &local);
    return buffer;
}

std::string stamp_text(double unix_seconds) {
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm local{};
    localtime_s(&local, &t);
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%m-%d %H:%M:%S", &local);
    return buffer;
}

std::string clock_seconds(double unix_seconds) {
    const std::time_t t = static_cast<std::time_t>(unix_seconds);
    std::tm local{};
    localtime_s(&local, &t);
    char buffer[32];
    std::strftime(buffer, sizeof buffer, "%H:%M:%S", &local);
    return buffer;
}

std::wstring info_label(const std::string& topic) { return T("info.open") + L" " + T("info." + topic + ".title"); }

namespace {

std::string endpoint_text(const EndpointResult& r) {
    if (r.succeeded()) {
        const auto elapsed = std::isfinite(r.elapsed) ? std::clamp(r.elapsed, 0.0, 120.0) : 0.0;
        return copy::format("endpoint.success", {{"ms", std::to_string(static_cast<long>(std::lround(elapsed * 1000)))}});
    }
    return U("endpoint." + std::string(to_string(r.state)));
}

std::string short_url(std::string url) {
    for (const char* prefix : {"https://", "http://"}) {
        const std::size_t n = std::strlen(prefix);
        if (url.compare(0, n, prefix) == 0) { url.erase(0, n); break; }
    }
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

}  // namespace

// Quick checks can finish before all sites respond.
std::vector<ChipSpec> check_chips([[maybe_unused]] Builder& builder, ViewContext& ctx, const EngineSnapshot& snap, const std::optional<InternetCheckReport>& internet) {
    std::vector<ChipSpec> out;
    const bool checking = snap.busy && !snap.verifying_memory && !snap.verifying_campus;
    const auto activity = ctx.app.internet_activity();
    const auto add = [&out](const std::wstring& name, const std::wstring& text, const std::string& tone) {
        out.push_back({name + L" " + text, tone, std::string(tone_icon(tone)), name + L"：" + text});
        out.back().label = name;
    };
    const auto endpoint = [&](const wchar_t* name, const EndpointResult* result) {
        if (checking) { add(name, T("dashboard.checking"), "busy"); return; }
        if (!result) { add(name, T("compat.result.notRun"), "neutral"); return; }
        if (result->succeeded()) { add(name, win::widen(endpoint_text(*result)), "success"); return; }
        if (std::string(to_string(result->state)) == "notCompleted") {
            const bool quick = internet && internet->base.mode == ProbeMode::quick;
            add(name, quick ? T("dashboard.notWaited") : T("compat.result.notRun"), "neutral");
            return;
        }
        add(name, win::widen(endpoint_text(*result)), "warning");
    };
    const auto system = ctx.app.system_connectivity();
    const bool system_only = (snap.verifying_memory || snap.verifying_campus || status::system_path_can_lead(snap)) &&
        system && system->online() && (!internet || !internet->base.online());
    endpoint(L"Apple", system_only ? &system->apple : internet ? &internet->base.apple : nullptr);
    endpoint(L"Microsoft", system_only ? &system->microsoft : internet ? &internet->base.microsoft : nullptr);
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact) {
        const auto endpoint_width = builder.widest_text(TextStyle::caption, {F("endpoint.success", {{"ms", "88888"}}), T("dashboard.checking"), T("dashboard.notWaited"),
            T("compat.result.notRun"), T("endpoint.timeout"), T("endpoint.dns"), T("endpoint.tls"), T("endpoint.redirect"),
            T("endpoint.unexpectedResponse"), T("endpoint.network"), T("endpoint.cancelled")});
        for (auto& chip : out) chip.sizing_detail = endpoint_width;
    }
    std::optional<std::wstring> website_width;
#endif
    const auto website = [&](const WebsiteTarget& target, const WebsiteCheck* result, bool follow_system_proxy, bool running = false) {
#ifdef SZU_VIEW_TESTING
        if (!ctx.ui.compact && !website_width) website_width = builder.widest_text(TextStyle::caption, {T("dashboard.checking"), T("compat.result.notRun"),
            T("website.state.accessible.title"), T("website.state.redirected.title"), T("website.state.authenticationRequired.title"),
            T("website.state.forbidden.title"), T("website.state.httpStatus.title"), T("website.state.dns.title"), T("website.state.tls.title"),
            T("website.state.timeout.title"), T("website.state.cancelled.title"), T("website.state.securityPolicy.title"), T("website.state.network.title")});
#endif
        const std::wstring name = win::widen(short_url(target.url));
        add(name, running ? T("dashboard.checking") : result ? T("website.state." + result->result.state + ".title") :
            T("compat.result.notRun"), running ? "busy" : result ? (result->result.passed() ? "success" : "warning") : "neutral");
        auto& chip = out.back();
        chip.id = "website.result." + target.id;
#ifdef SZU_VIEW_TESTING
        if (website_width) chip.sizing_detail = *website_width;
#endif
        chip.reserve_action = true;
        if (result && !running) {
            chip.name += L"，" + T("website.result.details");
            chip.action = [&ctx, captured = WebsiteDetails{target.id, follow_system_proxy, snap.epoch,
                                                          snap.report_revision, snap.generation, snap.checked_at}] {
                if (!captured.resolve(ctx.app,ctx.app.snapshot())) return ctx.refresh();
                ctx.ui.website_details = captured;
                ctx.open("websiteResult");
            };
        }
    };
    if (checking && activity) {
        for (const auto& target : activity->websites)
            website(target, nullptr, ctx.app.website_follow_system_proxy(), !activity->websites_deferred);
    } else if (checking || !internet || internet->websites_deferred) {
        const auto mode = !checking && internet ? internet->base.mode : snap.probe_mode;
        if (mode == ProbeMode::complete)
            for (const auto& target : ctx.app.website_targets()) if (target.enabled)
                website(target, nullptr, ctx.app.website_follow_system_proxy());
    } else {
        for (const auto& site : internet->websites) website(site.target, &site, internet->follow_system_proxy);
    }
    return out;
}

#ifdef SZU_VIEW_TESTING
#include "../tests/legacy_pages.inc"
#endif

namespace {
std::string tutorial_target(const UiState& ui, bool remembered) {
    const auto step = guide_name(ui.tutorial_step);
    if (step == "panel" || step == "marks") return "home.signal";
    if (step == "history") return "records.filter";
    if (step == "more") return "compact.more";
    if (step == "area") return "guard.area";
    if (step == "probe") return "probe.mode";
    if (step == "direct") return "settings.proxyAssistant";
    if (step == "appearance") return "appearance";
    if (step == "pin") return "settings.taskbar";
    if (step == "updates") return "settings.updates.auto";
    if (step == "welcome") return {};
    if (step == "finish") return ui.compact ? "settings.tutorial" : "settings.help";
    if (step == "memory" && (ui.compact || !remembered)) return "guard.memory";
    if (ui.compact && step == "recovery") return "settings.automatic";
    return step == "account" ? "home.account" : step == "recovery" || step == "memory" ? "home.guard" :
        step == "websites" ? "home.websites" : step == "network" ? "home.network" :
        step == "startup" ? "settings.launch" : step == "wifi" ? "wifi.autoJoin" : "status.headline";
}

void mark_tutorial_target(Scene& scene, const UiState& ui, float width) {
    const auto first = [&](std::initializer_list<const char*> ids) -> const Widget* {
        for (const auto* id : ids) if (const auto* item = scene.find(id)) return item;
        return nullptr;
    };
    const auto step = guide_name(ui.tutorial_step);
    const Widget* target = scene.find(tutorial_target(ui, false));
    if (step == "welcome") return;
    if (step == "panel") target = first({"home.signal", "status.headline"});
    if (step == "history") target = first({"records.filter", "records.search", "home.signal"});
    if (step == "account") target = first({"account.account", "account.change", "home.account"});
    if (step == "detection") target = first({"home.refresh", "home.action.check", "home.action.complete",
        "home.cancel", "home.action.cancel", "home.action.login", "home.signal"});
    if (step == "memory") target = first({"settings.guard.remember", "guard.remember", "guard.memory.cancel", "campus.verify", "guard.memory", "settings.guard.disclosure"});
    if (step == "recovery") target = scene.find("settings.automatic");
    if (step == "websites") target = first({"internet.url", "home.websites"});
    if (step == "network") target = first({"network.station.access", "home.network"});
    if (step == "wifi") target = scene.find("wifi.autoJoin");
    if (!target && ui.page == Page::settings) target = scene.find("settings.tab." + std::to_string(tutorial_settings_tab(ui.tutorial_step)));
    if (!target) target = scene.find("compact.more");
    if (!target) return;
    auto r = target->rect;
    if (target->id == "account.account") {
        if (const auto* last = scene.find("account.password")) r.bottom = last->rect.bottom;
        if (const auto* eye = scene.find("account.show")) r.right = std::max(r.right, eye->rect.right);
    }
    if (r.bottom <= r.top || r.right <= r.left) return;
    Widget ring;
    ring.id = "tutorial.target";
    ring.kind = Kind::panel;
    ring.border = "accent";
    ring.checked = true;
    ring.radius = design::size::control_radius + 3;
    ring.scrolls = target->scrolls;
    ring.right_pane = target->right_pane;
    ring.anchor = target->anchor;
    ring.rect = {std::max(3.f, r.left - 4), std::max(2.f, r.top - 3), std::min(width - 3, r.right + 4), r.bottom + 3};
    if (target->kind == Kind::signal) {
        // The signal starts exactly on the scroll clip. Inset the whole outline
        // so the rounded top and its centred stroke stay inside the viewport.
        ring.rect = {r.left + 6, r.top + 2, r.right - 6, r.bottom - 2};
    }
    scene.widgets.push_back(std::move(ring));
}

}  // namespace

int tutorial_settings_tab(int step) {
    const auto name = guide_name(step);
    if (name == "appearance" || name == "startup" || name == "pin" || name == "updates" || name == "finish") return 2;
    if (name == "websites" || name == "probe" || name == "direct") return 1;
    return name == "account" || name == "area" || name == "memory" || name == "recovery" || name == "wifi" ? 0 : -1;
}
void focus_tutorial(ViewContext& ctx) {
    if (ctx.show_guide_step) return ctx.show_guide_step(ctx.ui.tutorial_step);
    prepare_tutorial_page(ctx);
    ctx.refresh();
}

void prepare_tutorial_page(ViewContext& ctx) {
    const auto target = tutorial_target(ctx.ui, ctx.app.snapshot().recovery_setup_has_network);
    ctx.ui.page = target == "settings.launch" || target == "wifi.autoJoin" ? Page::settings : Page::connection;
    if (ctx.ui.compact) {
        const auto tab = tutorial_settings_tab(ctx.ui.tutorial_step);
        ctx.ui.page = tab >= 0 ? Page::settings : target == "records.filter" ? Page::records : Page::connection;
        if (target == "records.filter") ctx.ui.history_searching = false;
        ctx.ui.settings_tab = std::max(0, tab);
        ctx.ui.settings_guard_expanded = target == "guard.memory";
        ctx.ui.advanced_network = target == "home.network";
        ctx.ui.settings_edit_account = target == "home.account";
        ctx.ui.auto_login_prompt = false;
        ctx.ui.show_password = false;
    }
    if (ctx.ui.page != Page::connection) ctx.ui.proxy_rules_expanded = false;
    ctx.ui.home_focus = target.empty() ? "page.start" : target;
    if (target == "home.account") ctx.ui.show_password = false;
    if (target == "home.network") {
        ctx.ui.advanced_network = true; ctx.ui.proxy_rules_expanded = false;
        ctx.ui.detail_station = 0;
    }
}

float build_tutorial_note(Scene& scene, Canvas& canvas, ViewContext& ctx, float width, float height) {
    const auto prior = scene.layers.front().scroll;
    scene = Scene{};
    scene.flyout = true;
    scene.guide_note = true;
    canvas.set_compact_type(true);
    const auto snap = ctx.app.snapshot();
    Builder content(scene, canvas, 0, 16, std::max(1.f, width - 32), 8, false);
    build_tutorial_coach(content, ctx, snap, status::present(status::input_from(snap)));
    for (auto& w : scene.widgets) {
        w.scrolls = true;
        if (w.id == "tutorial.coach.title") w.live = true;
    }
    auto& page = scene.layers.front();
    page.content_height = std::ceil(content.y() + 12);
    page.viewport = {0, 0, width, height > 0 ? height : page.content_height};
    page.scroll = prior;
    scene.clamp_scroll(0);
    return page.content_height;
}

void build_page(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p) {
    if (ctx.ui.compact && ctx.ui.tool == "proxyAssistant") return build_overlay(b, ctx, "proxyAssistant", snap, p);
    if (ctx.ui.compact && ctx.ui.tool == "help") return build_compact_help(b, ctx, false);
    if (ctx.ui.compact && ctx.ui.tool == "about") return build_compact_about(b, ctx);
    const bool launch_notice = ctx.ui.page == Page::settings && (!ctx.ui.compact || ctx.ui.settings_tab == 2) &&
                               ctx.app.notice() == "error.launchUpdate";
    const auto& notice = ctx.app.notice();
    const bool on_panel = ctx.ui.compact && ctx.ui.page != Page::settings;
    const bool in_editor = (ctx.ui.compact && ctx.ui.page == Page::settings && ctx.ui.settings_tab == 0) ||
        (on_panel && ctx.ui.auto_login_prompt && !ctx.ui.home_form_suspended);
    const bool review = ctx.app.account_area_review_required() &&
        (notice == "compact.home.reviewArea" || notice == "compact.home.reviewAuto");
    const bool account_notice = (in_editor && (notice == "settings.account.readFailed" || review ||
        notice == ctx.ui.account_feedback)) ||
        (review && on_panel && ctx.ui.home_presentation && ctx.ui.home_presentation->headline == "compact.home.reviewTitle");
    const bool journal_notice = ctx.ui.compact && snap.recovery_unreadable && !ctx.app.read_only() &&
        notice == "compact.state.journal" &&
        ((ctx.ui.page == Page::settings && ctx.ui.settings_tab == 0) ||
         (on_panel && ctx.ui.home_presentation && ctx.ui.home_presentation->detail == notice));
    if (!notice.empty() && !launch_notice && !account_notice && !journal_notice) {
        b.banner("notice.close", ctx.app.notice() == "compact.state.checkAuto" ? "info" : "warning", T(ctx.app.notice()), L"", T("action.close"), [&ctx] {
            ctx.app.clear_notice();
            ctx.refresh();
        });
        b.gap(16);
    }
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact) return legacy::page(b, ctx, snap, p);
#endif
    if (ctx.ui.page == Page::settings) {
        build_compact_settings(b, ctx, snap, p);
        return;
    }
    const auto [fixed_header, history, network] = build_compact_home(b, ctx, snap, p);
    if (!history && !network) return finish_compact_home(b, ctx, snap);
    auto& scene = b.scene();
    {
        // Keep the live timeline anchored as either list scrolls. With little vertical
        // space, the whole body stays scrollable so every action is reachable.
        if (fixed_header) {
            for (auto& widget : scene.widgets)
                if (widget.layer == 0) widget.scrolls = false;
            scene.layers[0].viewport.top = b.y();
        }
        scene.layers[0].scroll = history ? ctx.ui.history_scroll : ctx.ui.details_scroll;
        ctx.ui.was_showing_history = history;
        ctx.ui.was_showing_details = network;
    }
    HistoryToolbar toolbar;
    if (history && network) {
        // Both columns retain the flyout's text and hit-area insets. The first
        // DIP of the details viewport belongs to its vertical separator.
        const float divider = std::round((2 * b.left() + b.width()) * 1.12f / 2.12f);
        const float left_width = divider - b.left() - design::size::pad;
        const float right_start = divider + 1 + design::size::pad;
        Layer& left_pane = scene.layers.front();
        auto& right_pane = scene.right_pane.emplace(left_pane);
        left_pane.viewport.right = right_pane.viewport.left = divider;
        right_pane.scroll = ctx.ui.details_scroll;
        Builder left(scene, b.canvas(), 0, b.left(), left_width, b.y());
        Builder right(scene, b.canvas(), 0, right_start, b.left() + b.width() - right_start, b.y());
        toolbar = build_compact_history(left, ctx);
        const auto first_right = scene.widgets.size();
        build_compact_network(right, ctx, snap, p);
        for (auto i = first_right; i < scene.widgets.size(); ++i) scene.widgets[i].right_pane = true;
        right_pane.content_height = right.y() - right_pane.viewport.top;
        b.set_y(left.y());
    } else {
        if (history) toolbar = build_compact_history(b, ctx);
        if (network) build_compact_network(b, ctx, snap, p);
    }
    const auto before_footer = b.y();
    finish_compact_home(b, ctx, snap);
    if (history && fixed_header)
        toolbar.pin_if_room(scene, scene.compact_footer_height + (b.y() - before_footer));
}

namespace {
float compact_topbar(Scene& scene, Canvas& canvas, ViewContext& ctx, float width,
                     const EngineSnapshot& snap, const status::Presentation& presentation) {
    ctx.ui.caption_width = 0;
    ctx.ui.caption_height = 40;
    ctx.ui.toolbar_height = 40;
    Builder controls(scene, canvas, 0, 0, width, 0, false);
    const bool help = ctx.ui.tool == "help", about = ctx.ui.tool == "about", direct = ctx.ui.tool == "proxyAssistant";
    if (ctx.ui.page != Page::settings && !help && !about && !direct) {
        build_compact_toolbar(controls, ctx, snap, presentation);
        return ctx.ui.toolbar_height;
    }
    const auto title = T(help ? "help.title" : about ? "compact.caption.about" :
                         direct ? "compact.caption.direct" : "settings.title");
    const float bar = std::max(32.f, canvas.measure(title, TextStyle::caption, width - 100).height + 8);
    ctx.ui.caption_height = bar;
    const auto control = [&](std::string id, std::string glyph, std::wstring name, float x, float w, std::function<void()> action) {
        Widget item;
        item.id = std::move(id); item.kind = Kind::button; item.role = Role::button;
        item.control = CompactControl::button;
        item.button = ButtonStyle::plain; item.icon = std::move(glyph); item.name = std::move(name);
        item.focusable = true; item.action = std::move(action);
        if (w > 44) item.group = "caption";                              // 工具窗右上角的关闭，和独立窗同一种画法
        item.rect = D2D1::RectF(x, 0, x + w, bar);
        controls.add(std::move(item));
    };
    if (ctx.ui.tool.empty()) control("settings.back", "arrow-left", T("compact.back"), 0, 40, [&ctx] { ctx.open("back"); });
    const float title_left = ctx.ui.tool.empty() ? 44.f : 36.f;
    if (!ctx.ui.tool.empty()) {
        Widget brand; brand.kind = Kind::icon; brand.icon = "appBrand"; brand.color = "textPrimary";
        brand.rect = D2D1::RectF(12, bar / 2 - 8, 28, bar / 2 + 8);
        controls.add(std::move(brand));
    }
    Widget heading; heading.kind = Kind::text; heading.role = Role::heading;
    heading.name = heading.text = title; heading.style = TextStyle::caption; heading.id = "settings.title";
    const float th = canvas.measure(title, heading.style, width - title_left - 50).height;
    heading.rect = D2D1::RectF(title_left, (bar - th) / 2, width - 50, (bar + th) / 2);
    controls.add(std::move(heading));
    control(help ? "help.close" : about ? "about.close" : direct ? "proxy.close" : "settings.close",
            "x", T("action.close"), width - 46, 46, [&ctx] { ctx.open("closeWindow"); });
    if (about || direct) return ctx.ui.toolbar_height = bar;
    const float inset = help ? design::size::pad : 8.f;
    Builder tabs(scene, canvas, 0, inset, width - 2 * inset, bar + 4, false);
    if (help) build_help_search(tabs, ctx);
    else build_compact_settings_tabs(tabs, ctx);
    ctx.ui.toolbar_height = tabs.y() + (help ? 10 : 0);
    return ctx.ui.toolbar_height;
}
}  // namespace

std::wstring_view compact_tooltip_text(const Widget& item) {
    if (item.secret || item.name.empty() || item.kind == Kind::field) return {};
    if (item.kind == Kind::toggle && item.id == "home.autoLogin") return item.detail;
    if (item.role == Role::link && !item.detail.empty()) return item.detail;
    if (item.kind == Kind::text && item.role == Role::text &&
        (item.id == "home.networkName" || (item.id == "home.station.network" && item.compact))) return item.name;
    if ((item.kind == Kind::button || item.kind == Kind::spinner) && (item.text.empty() || item.compact))
        return item.name;
    return {};
}

float focus_scroll_margin(const Widget& item, const Layer& pane) {
    const float space = pane.viewport.bottom - pane.viewport.top - (item.rect.bottom - item.rect.top);
    return std::clamp(space / 2, 0.0f, 16.0f);
}

void fit_guard_disclosure(Scene& scene, float viewport_bottom) {
    const auto* button = scene.find("settings.guard.disclosure");
    if (!button) return;
    auto& pane = scene.pane(*button);
    const auto* status = scene.find("status.campusVerification");
    const float bottom = status ? status->rect.bottom : button->rect.bottom;
    const float limit = button->rect.top - pane.viewport.top;
    pane.scroll = std::min(limit, std::max(pane.scroll, bottom - viewport_bottom));
}

void build_scene(Scene& scene, Canvas& canvas, ViewContext& ctx, float width, float height) {
    canvas.set_compact_type(ctx.ui.compact);
    scene.flyout = ctx.ui.compact && ctx.ui.anchored && ctx.ui.tool.empty();
    scene.panel = ctx.ui.compact && ctx.ui.tool.empty() && ctx.ui.page != Page::settings;
    if (ctx.ui.home_focus == "home.account") ctx.ui.show_password = false;
#ifdef SZU_VIEW_TESTING
    if (ctx.ui.home_focus == "home.account") ctx.ui.account_expanded = true;
    if (ctx.ui.home_focus == "home.websites") ctx.ui.websites_expanded = true;
#endif
    const std::vector<Layer> previous = scene.layers;
    if (ctx.ui.was_showing_history) ctx.ui.history_scroll = previous[0].scroll;
    if (ctx.ui.was_showing_details)
        ctx.ui.details_scroll = scene.right_pane ? scene.right_pane->scroll : previous[0].scroll;
    const bool leaving_list = ctx.ui.was_showing_history || ctx.ui.was_showing_details;
    ctx.ui.was_showing_history = ctx.ui.was_showing_details = false;
    scene.right_pane.reset();
    scene.compact_fixed_header_min = 0;
    scene.compact_history_bar = {};
    scene.reset_compact_stations();
    scene.signal_input.reset();
    scene.widgets.clear();
    scene.layers.assign(1 + ctx.ui.overlays.size(), Layer{});
    for (std::size_t i = 0; i < scene.layers.size() && i < previous.size(); ++i) scene.layers[i].scroll = previous[i].scroll;
    if (leaving_list) scene.layers[0].scroll = 0;
    const EngineSnapshot snap = ctx.app.snapshot();
    const status::Presentation p = status::present(status::input_from(snap));

    if (ctx.ui.compact) {
        auto& ui = ctx.ui;
        const int next = ui.page == Page::settings ? std::clamp(ui.settings_tab, 0, 2) : -1;
        if (ui.visible_settings_tab != next) {
            if (ui.visible_settings_tab >= 0) ui.settings_scroll[ui.visible_settings_tab] = scene.layers[0].scroll;
            if (next >= 0) {
                scene.layers[0].scroll = ui.settings_scroll[next];
                if (ui.home_focus == "page.start") ui.home_focus.clear();
            }
            ui.visible_settings_tab = next;
        }
    }
    const float bar_h =
#ifdef SZU_VIEW_TESTING
        !ctx.ui.compact ? legacy::topbar(scene, canvas, ctx, width) :
#endif
        compact_topbar(scene, canvas, ctx, width, snap, p);
    scene.chrome_height = bar_h;
    const float page_top = bar_h;
    const bool settings = ctx.ui.compact && ctx.ui.page == Page::settings;
    const bool direct = ctx.ui.compact && ctx.ui.tool == "proxyAssistant";
    const bool about = ctx.ui.compact && ctx.ui.tool == "about";
    const bool help = ctx.ui.compact && ctx.ui.tool == "help";
    const float padding = !ctx.ui.compact ? tokens::kSpaceXxl : design::size::pad;
    const float content_max = ctx.ui.page == Page::connection ? tokens::kSizePanelMaxWidth : tokens::kSizeContentMaxWidth;
    const float column = std::min(content_max, width - 2 * padding);
    const float left = settings ? padding : std::max(padding, (width - column) / 2);
    const float before = !ctx.ui.compact ? tokens::kSpaceXl : settings ? design::size::page_top : about ? 18.f : direct ? 10.f : 0.f;
    const float after = !ctx.ui.compact ? tokens::kSpaceXl : settings ? design::size::page_top : about ? 24.f : direct ? 20.f : help ? 24.f : 0.f;
    Builder page(scene, canvas, 0, left, column, page_top + before);
    scene.layers[0].viewport = D2D1::RectF(0, page_top, width, height);
    build_page(page, ctx, snap, p);
    scene.layers[0].content_height = page.y() + after - scene.layers[0].viewport.top;
    // The hero headline is the polite live region; the busy icon spins (unless reduced motion).
    for (Widget& w : scene.widgets) {
        if (w.layer == 0 && w.kind == Kind::text && w.style == TextStyle::hero) {
            w.role = Role::status;
            w.live = true;
            w.id = "status.headline";
        }
        if (w.kind == Kind::icon && w.icon == "loader") w.kind = Kind::spinner;
    }
    if (ctx.ui.tutorial_visible && ctx.ui.overlays.empty()) mark_tutorial_target(scene, ctx.ui, width);
    for (std::size_t i = 0; i < ctx.ui.overlays.size(); ++i) {
        const int layer = static_cast<int>(i) + 1;
        const auto& name = ctx.ui.overlays[i];
        if (ctx.ui.compact && compact_dialog(name)) {
            const float card_w = std::min(design::size::dialog_width * std::clamp(canvas.text_rendering_info().text_scale, 1.f, 1.15f), width - 32);
            Builder dialog(scene, canvas, layer, (width - card_w) / 2, card_w, bar_h, false);
            build_compact_confirmation(dialog, ctx, name, snap, std::max(1.f, height - bar_h));
            continue;
        }
#ifdef SZU_VIEW_TESTING
        if (!ctx.ui.compact && legacy::overlay(scene, canvas, ctx, snap, p, name, layer, bar_h, width, height)) continue;
#endif
        const float card_w = std::min(ctx.ui.compact ? design::size::dialog_width : 520.f, width - 32);
        const float x = (width - card_w) / 2;
        Builder b(scene, canvas, layer, x, card_w, bar_h + 20);
        if (ctx.ui.compact) {
            Widget bg; bg.kind = Kind::panel; bg.control = CompactControl::dialog;
            bg.radius = design::size::panel_radius;
            bg.rect = D2D1::RectF(x,b.y(),x+card_w,b.y());
            const auto at = scene.widgets.size();
            b.add(std::move(bg));
            Builder inside(scene, canvas, layer, x+24, card_w-48, b.y()+22);
            build_overlay(inside, ctx, name, snap, p);
            b.set_y(inside.y()+22);
            scene.widgets[at].rect.bottom=b.y();
            scene.layers[static_cast<std::size_t>(layer)].frame = scene.widgets[at].rect;
        } else {
            b.card_begin("surface", "borderStrong", 20, 16);
            build_overlay(b, ctx, name, snap, p);
            b.card_end();
        }
        Layer& l = scene.layers[static_cast<std::size_t>(layer)];
        l.modal = true;
        l.viewport = D2D1::RectF(0, bar_h, width, height);
        l.content_height = b.y() + 20 - bar_h;
    }
#ifdef SZU_VIEW_TESTING
    if (!ctx.ui.compact) legacy::caption(scene, ctx.ui, width, bar_h);
#endif
    // 独立设置窗在确定展开后的高度后再定位，避免先按旧高度滚动再逐帧滚回。
    const bool defer_guard = ctx.panel && settings && ctx.ui.home_focus == "settings.guard.disclosure";
    if (!defer_guard && ctx.ui.overlays.empty() && !ctx.ui.home_focus.empty()) {
        if (ctx.ui.home_focus == "page.start") scene.layers[0].scroll = 0;
        else if (ctx.ui.home_focus == "settings.guard.disclosure") fit_guard_disclosure(scene, height);
        else if (const auto* target = scene.find(ctx.ui.home_focus);
                 target && (target->scrolls || target->id != "records.search")) {
            const float top = target->rect.top;
            auto& pane = scene.pane(*target);
            const float margin = target->kind == Kind::field ? focus_scroll_margin(*target, pane) : 16.0f;
            pane.scroll = std::max(0.0f, top - (pane.viewport.top + margin));
            if (ctx.ui.compact && ctx.ui.tutorial_visible && ctx.ui.home_focus == "home.account") {
                const auto* account = scene.find("account.account");
                const auto* password = scene.find("account.password");
                if (account && password) {
                    const auto bottom = std::min(password->rect.bottom + 8.f,
                        account->rect.top + pane.viewport.bottom - pane.viewport.top);
                    pane.scroll = std::max(pane.scroll, bottom - pane.viewport.bottom);
                }
            }
        }
        ctx.ui.home_focus.clear();
    }
    for (int i = 0; i <= scene.top_layer(); ++i) scene.clamp_scroll(i);
}

}  // namespace szu::app
