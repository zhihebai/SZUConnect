#pragma once

#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

inline constexpr float kPanel = static_cast<float>(CompactWindow::width);

void render_home_projection(View& panel, const std::string& id, const EngineSnapshot& sample_state,
                            const char* action, float scale = 1.f) {
    auto& ui = panel.ui;
    auto& scene = panel.host.scene;
    auto& canvas = panel.canvas;
    panel.host.scale = 2;
    canvas.set_dpi(192);
    stage = "isolated panel " + id;
    canvas.set_text_scale(scale);
    const auto projection = status::present(status::input_from(sample_state));
    const auto layout = [&](float h) {
        scene = Scene{};
        scene.panel = true;
        scene.flyout = ui.anchored;
        scene.paint_fields = true;
        Builder top(scene, canvas, 0, 0, kPanel, 0, false);
        build_compact_toolbar(top, panel.context, sample_state, projection);
        scene.chrome_height = top.y();
        auto& layer = scene.layers.front();
        layer.viewport = D2D1::RectF(0, top.y(), kPanel, h);
        Builder body(scene, canvas, 0, design::size::pad, kPanel - 2 * design::size::pad, top.y());
        build_compact_home(body, panel.context, sample_state, projection);
        finish_compact_home(body, panel.context, sample_state);
        layer.content_height = body.y() - top.y();
        panel.host.access.structure_changed();
        return std::ceil(body.y() + scene.compact_footer_height);
    };
    const float height = layout(720);
    ComPtr<IWICBitmap> image;
    checked(panel.imaging->CreateBitmap(static_cast<UINT>(2 * kPanel), static_cast<UINT>(height * 2), GUID_WICPixelFormat32bppBGR,
            WICBitmapCacheOnLoad, &image), "gallery bitmap");
    require(canvas.attach_bitmap(panel.host.window, 192, image.Get()), "gallery Direct2D target");
    require(std::abs(layout(height) - height) <= 1, "stable preferred height");
    panel.geometry(kPanel, height);
    require(panel.widget("status.headline").name == T(ui.home_presentation->headline) &&
            !panel.widget("home.networkName").name.empty() && panel.widget(action).focusable,
            "projected panel has the expected accessible command");
    const auto& line = panel.widget("home.signal");
    require(scene.signal_input && line.rect.left == 0 && line.rect.right == kPanel &&
            line.rect.bottom - line.rect.top == 44, "full-width live signal");
    require(!canvas.update_motion(scene, true, true) && !canvas.update_motion(scene, false, false), "still frame");
    require(canvas.begin(), "gallery paint begin");
    paint(canvas, make_palette(false, false), scene, {}, kPanel, height, 0);
    require(canvas.end(), "gallery paint end");
    if (id == "16-recovered") {
        const auto corner = [&] {
            WICRect region{static_cast<INT>(2 * kPanel) - 92, 0, 92, 64};
            std::vector<BYTE> bytes(92 * 64 * 4);
            checked(image->CopyPixels(&region, 92 * 4, static_cast<UINT>(bytes.size()), bytes.data()),
                    "capture detached close location");
            return bytes;
        };
        const auto original = corner();
        for (const auto* stale : {"compact.close", "frame.close", "settings.close"}) {
            require(canvas.begin(), "paint with old caption feedback");
            paint(canvas, make_palette(false, false), scene, Interaction{stale, stale, stale}, kPanel, height, 0);
            require(canvas.end() && original == corner(), "old caption states leave the anchored corner unchanged");
        }
    }
    ++frames;
    if (!panel.output.empty()) {
        write_png(panel.imaging, image.Get(), panel.output / ("final-panel-" + id + ".png"));
        require(canvas.begin(), "night projection begin");
        paint(canvas, make_palette(true, false), scene, {}, kPanel, height, 0);
        require(canvas.end(), "night projection end");
        write_png(panel.imaging, image.Get(), panel.output / ("night-final-panel-" + id + ".png"));
    }
}

void compact_home_fixture_gallery(View& host) {
    HomeTimerWindow window;
    {
        class Tunnel final : public campusverificationruntime::Fake {
        public:
            win::NetworkSnapshot capture_network() override {
                auto result = campusverificationruntime::Fake::capture_network();
                result.path.tunnel = result.tunnel.tunnel = true;
                return result;
            }
            ConnectivityReport probe(ProbeMode mode, const CancelToken&) override {
                ++probes;
                return sample(mode, false);
            }
            std::optional<ConnectivityReport> system_connectivity(ProbeMode mode, const CancelToken&) override {
                ++system_probes;
                return sample(mode, false);
            }
        };
        auto services = std::make_unique<Tunnel>();
        auto* fake = services.get();
        AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        require(app.offline_smoke(), "proxy gallery uses injected services");
        for (unsigned round = 1; round <= 2; ++round) {
            require(app.check(), "paired proxy check accepted");
            wifiruntime::wait_for([&] {
                app.on_changed();
                return !app.worker_active() && !app.snapshot().busy && !app.system_connectivity_running() &&
                       app.proxy_assistant_suggestion().connection_failures == round;
            });
            require(app.should_suggest_proxy_assistant() == (round == 2), "only repeated failures suggest a proxy check");
        }
        View panel(app, host.context.hwnd, host.imaging, host.output);
        panel.render("final-panel-11-proxy", kPanel, 0);
        require(panel.widget("home.action.proxyAssistant").enabled && fake->probes && fake->system_probes &&
                !fake->evidence().network_calls && !fake->evidence().fake_auth_submissions,
                "the proxy suggestion is a diagnostic action");
        app.shutdown();
    }
    {
        auto services = std::make_unique<wifiruntime::Fake>();
        auto* fake = services.get();
        fake->block = true;
        AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        require(app.offline_smoke() && app.can_search_wifi_once() && !app.wifi_preferences().auto_join,
                "one-time search is available with automatic Wi-Fi off");
        View panel(app, host.context.hwnd, host.imaging, host.output);
        panel.render("final-panel-13-search", kPanel, 0);
        panel.click("home.action.searchWiFi");
        wifiruntime::wait_for([&] { return fake->evidence().fake_wifi_calls > 0; });
        require(app.wifi_searching(), "the injected radio is searching");
        panel.render("final-panel-14-searching", kPanel, 0);
        panel.click("home.action.cancelWiFi");
        wifiruntime::wait_for([&] { return fake->wifi_cancelled.load(); });
        require(fake->wifi_cancelled && fake->evidence().fake_wifi_calls == 1 && !app.wifi_preferences().auto_join &&
                !fake->evidence().fake_auth_submissions && !fake->evidence().wifi_calls && !fake->evidence().network_calls,
                "cancelling a single radio search changes no automatic preference or real connection");
        app.shutdown();
    }
    {
        class Namesake final : public wifiruntime::Fake {
        public:
            win::NetworkSnapshot capture_network() override {
                auto result = wifiruntime::Fake::capture_network();
                result.current_label = NetworkLabel{"SZU-fixture", "wifi", "SZU-fixture", false};
                return result;
            }
        };
        auto services = std::make_unique<Namesake>();
        auto* fake = services.get();
        fake->physical_path = true;
        AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        auto current = app.snapshot();
        current.status = EngineStatus::needsTrust;
        current.auto_login = AutoLoginState::needsTrust;
        current.can_trust = current.can_remember = current.has_saved = true;
        current.remembered = current.trusted = false;
        current.checked_at = AppController::wall_now();
        current.last_report = ConnectivityReport::simple(true, true);
        View panel(app, host.context.hwnd, host.imaging, host.output);
        render_home_projection(panel, "24-namesake", current, "home.action.allow");
        require(panel.widget("home.explanation").text == T("compact.state.sameName") && !app.snapshot().trusted &&
                !fake->evidence().fake_auth_submissions && !fake->evidence().fake_wifi_calls,
                "a matching SSID is an explanation, never authorization");
        app.shutdown();
    }
}

// Project synthetic snapshots through the production toolbar, signal and footer.
// The fake controller has no system result, so it cannot mask the physical fixture.
void compact_home_gallery(View& host) {
    compact_home_fixture_gallery(host);
    HomeTimerWindow window;
    auto services = std::make_unique<Services>(Scenario::daily);
    auto* fake = services.get();
    AppController app(window.hwnd, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    View panel(app, host.context.hwnd, host.imaging, host.output);
    auto& ui = panel.ui;
    auto& scene = panel.host.scene;
    const auto base = app.snapshot();
    const auto now = AppController::wall_now();
    require(app.offline_smoke() && app.observing_network() && base.has_saved && base.network_available &&
            !base.busy && !base.last_report, "isolated gallery starts before any network check");

    const auto files = fake->files;
    auto connected = base;
    connected.status = EngineStatus::online;
    connected.checked_at = now;
    connected.last_report = sample(ProbeMode::quick, true);
    connected.online = true;
    connected.trusted = connected.remembered = true;
    connected.mode = MonitoringMode::recover;
    connected.holds.clear();
    connected.paused = connected.dormitory_required = false;
    connected.needs_selection = connected.conflicting_campus_hints = false;
    connected.required_campus_confirmed = true;
    connected.can_verify_campus = false;
    auto offline = connected;
    offline.status = EngineStatus::offline;
    offline.last_report = sample(ProbeMode::quick, false);
    offline.last_report->apple.state = EndpointState::redirect;
    offline.last_report->apple.campus_area_hint = CampusPortalHint::teaching;
    offline.diagnosis = Diagnosis::portal;
    offline.online = false;
    auto trust = connected;
    trust.status = EngineStatus::needsTrust;
    trust.trusted = trust.remembered = false;
    trust.can_trust = trust.can_remember = true;
    trust.auto_login = AutoLoginState::needsTrust;

    const auto render = [&](const std::string& id, const EngineSnapshot& sample_state, const char* action,
                            const float scale = 1.f) {
        render_home_projection(panel, id, sample_state, action, scale);
    };
    render("02-unchecked", base, "home.action.check");
    auto manual = offline;
    manual.mode = MonitoringMode::manual;
    render("03-manual", manual, "home.action.login");
    require(scene.compact_footer_bottom == 196 && !panel.widget("home.autoLogin").checked,
            "offline stations add 28 DIP above the footer without consuming the signal margin");
    for (const auto& item : {std::pair{"home.station.network", "network.0"},
                             std::pair{"home.station.campus", "network.1"},
                             std::pair{"home.station.internet", "network.2"}}) {
        panel.click(item.first);
        require(panel.opened == item.second, "the station opens its own details");
    }
    auto busy = offline;
    busy.busy = true;
    busy.busy_kind = OperationKind::automatic;
    busy.status = EngineStatus::discovering;
    render("04-confirming", busy, "home.action.cancel");
    busy.status = EngineStatus::loggingIn;
    busy.submission_pending = true;
    render("05-submitting", busy, "home.action.cancel");
    busy.status = EngineStatus::verifying;
    busy.submission_pending = false;
    render("06-verifying", busy, "home.action.cancel");
    auto held = offline;
    held.status = EngineStatus::rejected;
    render("07-rejected", held, "home.action.update");
    require(panel.widget("home.paused").color == "textSecondary" && !scene.find("home.autoLogin") &&
            panel.widget("home.action.update").button == ButtonStyle::primary, "the rejection is visible in the title");
    ui.auto_login_prompt = true;
    render("22-review", held, "account.save");
    ui.auto_login_prompt = false;
    held.status = EngineStatus::uncertain;
    render("08-unknown", held, "home.action.complete");
    held.status = EngineStatus::security;
    held.can_recheck_tls = true;
    render("09-security", held, "home.action.verify");
    require(!scene.find("home.refresh") && panel.widget("home.action.verify").button == ButtonStyle::primary &&
            panel.widget("home.paused").color == "textSecondary", "a single explicit recheck follows a security failure");
    held.last_report = connected.last_report;
    held.online = true;
    render("25-paused", held, "home.action.verify");
    require(panel.widget("home.paused").color == "warning" && scene.find("home.refresh") &&
            panel.widget("home.action.verify").button == ButtonStyle::secondary, "pause stands out beside a connected signal");
    auto service = offline;
    service.status = EngineStatus::unavailable;
    service.can_verify_campus = true;
    render("10-unavailable", service, "home.action.verify");
    require(scene.find("home.refresh"), "a campus service retry keeps ordinary refresh available");
    auto selection = offline;
    selection.needs_selection = true;
    render("12-selection", selection, "home.action.teaching");
    require(panel.widget("home.action.dormitory").enabled && !panel.widget("home.autoLogin").scrolls &&
            scene.find("home.question") && !scene.find("home.action.login"), "choosing a portal is a separate question");
    render("15-trust", trust, "home.action.allow");
    require(scene.find("home.autoLogin") && panel.widget("home.action.once").enabled &&
            !panel.widget("home.refresh").scrolls && !scene.find("home.action.login"),
            "trust and automatic login are separate decisions");
    render("15-trust-large", trust, "home.action.allow", 1.5f);

    ui.decline_prompt(trust, app);
    const auto suppressed = ui.declined_prompt(trust, app);
    require(suppressed == trust.epoch && ui.declined_attachments.size() == 1,
            "declining remembers only a strong attachment in the open window");
    ++trust.epoch;
    require(ui.declined_prompt(trust, app) == trust.epoch, "a reconnect on the same attachment keeps the decision");
    ui.home_feedback = T("compact.panel.enabled");
    ui.home_feedback_epoch = trust.epoch;
    ui.home_feedback_until = AppController::wall_now() + 5;
    render("23-declined", trust, "home.refresh");
    require(!scene.find("home.action.allow") && !scene.find("home.question") && panel.widget("home.autoLogin").checked &&
            panel.widget("home.networkName").text == ui.home_presentation->network &&
            compact_tooltip_text(panel.widget("home.networkName")) == ui.home_presentation->network,
            "declining trust keeps the network name visible despite earlier switch feedback");
    auto other = trust;
    other.authentication_route = fake->wifi();
    other.authentication_route->identity = "different-network-same-label";
    require(!ui.declined_prompt(other, app), "a different physical route cannot inherit a refusal from its name");
    other = trust;
    other.multiple_networks = true;
    require(!ui.declined_prompt(other, app), "multiple connections need new evidence");
    UiState ambiguous;
    ambiguous.decline_prompt(other, app);
    ++other.epoch;
    require(!ambiguous.declined_prompt(other, app), "ambiguous refusal lasts only for the current epoch");
    require(!UiState{}.declined_prompt(trust, app), "no refusal persists into a fresh process");
    ui = {};
    ui.compact = ui.anchored = true;
    ui.home_feedback_epoch = connected.epoch;
    ui.home_feedback_until = now + 60;
    ui.home_feedback = F("compact.panel.restored", {{"time", "10:05"}});
    render("16-recovered", connected, "home.refresh");
    require(panel.widget("home.networkName").text == ui.home_feedback, "recovery feedback uses the sampled loss time");
    ui.home_feedback = T("compact.panel.enabled");
    render("30-enabled", connected, "home.refresh");
    ui.home_feedback_until = now - 1;
    ui.home_taskbar_hint = true;
    render("18-taskbar", connected, "home.taskbar.view");
    require(panel.widget("home.networkName").text == ui.home_presentation->network &&
            scene.compact_footer_bottom == 208, "expired feedback yields to network name, taskbar tip above footer");
    const auto stale_tip = panel.widget("home.taskbar.view").action;
    panel.opened.clear();
    panel.click("home.taskbar.dismiss");
    stale_tip();
    require(panel.opened.empty() && !ui.home_taskbar_hint, "dismissal invalidates a retained taskbar action");
    ui.update_available = true;
    ui.update_version = L"1.2.1";
    render("17-update", connected, "home.update.view");
    ui.update_available = false;
    auto limited = connected;
    Hold teaching;
    teaching.area = CampusArea::teaching;
    teaching.reason = HoldReason::credentials;
    teaching.origin = HoldOrigin::explicitArea;
    limited.holds = {teaching};
    limited.area = CampusArea::dormitory;
    render("26-one-entry", limited, "home.action.account");
    require(panel.widget("home.action.account").button == ButtonStyle::secondary && scene.find("home.refresh"),
            "single-entry review is a secondary action");
    auto cooling = offline;
    cooling.status = EngineStatus::coolingDown;
    cooling.cooldown_remaining = 42;
    render("27-wait", cooling, "home.action.check");
    auto expired = connected;
    expired.checked_at = now - 540;
    render("28-expired", expired, "home.action.check");
    require(!scene.find("home.action.login") && !ui.home_presentation->checked_at,
            "an old success cannot replace a fresh check");
    require(fake->files == files && !fake->probes && !fake->system_probes && !fake->save_attempts &&
            !fake->evidence().fake_auth_submissions && !fake->evidence().fake_wifi_calls &&
            base.trusted == app.snapshot().trusted && base.memory_count == app.snapshot().memory_count,
            "rendering and declining do not perform checks, sign in or change authorization");
    app.shutdown();
}
