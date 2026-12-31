#pragma once
#include "wifi_runtime_tests.hpp"
#include <condition_variable>
#include <mutex>
#include <stdexcept>

namespace manualnetworkruntime {
class Fake : public wifiruntime::Fake {
public:
    explicit Fake(const std::string& mode = "manual") : ui_thread(std::this_thread::get_id()) {
        files[L"settings.json"] = "{\"formatVersion\":1,\"monitoringMode\":\"" + mode +
            "\",\"area\":\"teaching\",\"probeMode\":\"complete\",\"appearanceMode\":\"system\"}";
        szu::NetworkMemory memory("00112233445566778899aabbccddeeff");
        memory.remember(route(false).descriptor, "teaching", true, false, szu::app::AppController::wall_now(), "11223344");
        memory.remember(route(true).descriptor, "teaching", true, false, szu::app::AppController::wall_now(), "55667788");
        files[L"network-memory.json"] = memory.encode();
    }
    static szu::physical::Route route(bool wired) {
        szu::physical::Route r;
        r.interface_key = wired ? "fixture-manual-wired" : "fixture-manual-wifi";
        r.interface_index = wired ? 23 : 22; r.interface_luid = r.interface_index;
        r.source_ipv4 = wired ? "198.51.100.7" : "192.0.2.7"; r.addresses = {r.source_ipv4};
        r.dns_servers = {wired ? "198.51.100.53" : "192.0.2.53"};
        r.gateway_ipv4 = wired ? "198.51.100.1" : "192.0.2.1";
        r.identity = wired ? "fixture-manual-wired-lease" : "fixture-manual-wifi-lease";
        r.is_system_primary = true; r.display_name = wired ? "Fixture cable" : "Fixture Wi-Fi";
        r.descriptor = {wired ? "ethernet" : "wifi", {{"gw", wired ? "02:00:00:00:00:23" : "02:00:00:00:00:22"},
            {"gwip", r.gateway_ipv4}, {"net", wired ? "198.51.100.0/24" : "192.0.2.0/24"}}};
        return r;
    }
    szu::win::NetworkSnapshot capture_network() override {
        ++captures;
        const auto attachment = route(wired);
        szu::win::NetworkSnapshot result;
        result.access = attachment.descriptor.kind; result.tunnel_known = true;
        result.path.usable = result.path.link_active = true;
        result.path.requires_physical_binding = true; result.path.tunnel = true;
        result.path.identity = attachment.identity; result.path.descriptors = {attachment.descriptor};
        result.path.physical_candidates = {attachment};
        if (block_next.exchange(false)) {
            capture_off_ui = std::this_thread::get_id() != ui_thread;
            capture_waiting = true;
            std::unique_lock<std::mutex> lock(mutex);
            if (!cv.wait_for(lock, std::chrono::seconds(2), [&] { return released; })) capture_timed_out = true;
        }
        ++captures_completed;
        if (fail_capture) throw std::runtime_error("isolated capture failure");
        return result;
    }
    bool set_expected_physical_route(const std::optional<szu::physical::Route>& value) override {
        bound = value;
        return value && *value == route(wired);
    }
    szu::ConnectivityReport probe(szu::ProbeMode mode, const szu::CancelToken&) override {
        ++probes;
        if (block_probe.exchange(false)) {
            probe_waiting = true;
            std::unique_lock<std::mutex> lock(mutex);
            if (!cv.wait_for(lock, std::chrono::seconds(2), [&] { return released; })) capture_timed_out = true;
        }
        auto result = szu::ConnectivityReport::simple(online || submitted, online || submitted);
        result.mode = mode;
        if (!result.online()) {
            result.apple.state = result.microsoft.state = szu::EndpointState::redirect;
            result.apple.campus_area_hint = result.microsoft.campus_area_hint = szu::CampusPortalHint::teaching;
        }
        return result;
    }
    std::optional<szu::ConnectivityReport> system_connectivity(szu::ProbeMode mode, const szu::CancelToken&) override {
        auto result = szu::ConnectivityReport::simple(true, true); result.mode = mode; return result;
    }
    szu::CampusDiscovery discover(szu::CampusArea, const szu::CancelToken&) override {
        ++discoveries; return {szu::Discovery::confirmed, szu::Discovery::confirmed, true};
    }
    szu::LoginAttempt attempt(const szu::Credentials& credentials, szu::CampusArea area, const szu::CancelToken&) override {
        ++attempts;
        if (credentials != szu::Credentials{"offline-fixture", "offline-password"} || area != szu::CampusArea::teaching || !bound)
            return {};
        submitted_on = bound->interface_key;
        ++evidence().fake_auth_submissions; submitted = true;
        szu::LoginAttempt result; result.outcome = szu::Outcome::success; return result;
    }
    void release_capture() {
        { std::lock_guard<std::mutex> lock(mutex); released = true; }
        cv.notify_all();
    }
    std::atomic<bool> wired{false}, online{false}, submitted{false}, block_next{false}, fail_capture{false};
    std::atomic<bool> capture_waiting{false}, capture_off_ui{false}, capture_timed_out{false};
    std::atomic<bool> block_probe{false}, probe_waiting{false};
    std::atomic<int> captures{0}, captures_completed{0}, probes{0}, discoveries{0}, attempts{0};
    std::optional<szu::physical::Route> bound;
    std::string submitted_on;
private:
    std::thread::id ui_thread;
    std::mutex mutex;
    std::condition_variable cv;
    bool released = false;
};

inline void drain(szu::app::AppController& app, const std::function<bool()>& done) {
    wifiruntime::wait_for([&] { app.on_changed(); return done() && !app.snapshot().busy; });
    app.on_changed();
}

class PreflightFake final : public Fake {
public:
    PreflightFake() {
        online = true;
        files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"manual","area":"teaching","probeMode":"quick","appearanceMode":"system"})";
        szu::WebsitePreferences sites;
        sites.targets.push_back({"example", "https://example.invalid/", true});
        files[L"websites.json"] = *sites.encode();
    }
    szu::win::NetworkSnapshot capture_network() override {
        auto result = Fake::capture_network();
        result.path.tunnel = tunnel;
        return result;
    }
    szu::ConnectivityReport probe(szu::ProbeMode mode, const szu::CancelToken& token) override {
        auto report = Fake::probe(mode, token);
        if (mode == szu::ProbeMode::quick) {
            ++quick;
            report.microsoft.state = szu::EndpointState::notCompleted;
        } else if (partial && !submitted) report.microsoft.state = szu::EndpointState::timeout;
        return report;
    }
    szu::WebsiteCheckResult check_website(const std::string&, bool, const szu::CancelToken&) override {
        ++websites;
        return website;
    }
    std::atomic<bool> partial{false}, tunnel{true};
    std::atomic<int> websites{0}, quick{0};
    szu::WebsiteCheckResult website{"accessible", 200, 0.1};
};

template<class Check> void verify_preflight(Check& check) {
    using namespace szu;
    using namespace szu::app;
    for (const std::string scene : {"healthy", "partial", "403", "tls", "redirect", "campus", "timeout",
                                    "expired", "changed", "tunnel", "close", "ordinary"}) {
        auto services = std::make_unique<PreflightFake>();
        auto* fake = services.get();
        fake->partial = scene == "healthy" || scene == "partial" || scene == "changed" || scene == "ordinary";
        if (!fake->partial) fake->website = {"timeout", 0, 0, WebsiteRecoverySignal::connectionFailure};
        AppController app(nullptr, RuntimeMode::normal, std::move(services));
        app.start();
        const auto original_settings = fake->files.at(L"settings.json");
        app.check_complete();
        drain(app, [&] { return !app.worker_active() && app.last_checked() && app.system_checked_at() && !app.system_connectivity_running(); });
        const auto first = app.snapshot();
        check(first.probe_mode == ProbeMode::quick && app.can_preflight_login(first, AppController::wall_now()) &&
            fake->websites == 1 && fake->probes == 1 && !fake->attempts,
            "a complete partial observation under quick preferences is eligible only for explicit preflight");
        const int captures = fake->captures;
        if (scene == "healthy") fake->partial = false;
        if (scene == "403") fake->website = {"forbidden", 403, 0};
        if (scene == "tls") fake->website = {"tls", 0, 0};
        if (scene == "redirect") fake->website = {"redirected", 302, 0};
        if (scene == "campus") fake->website = {"redirected", 302, 0, WebsiteRecoverySignal::campusRedirect};
        if (scene == "tunnel") fake->tunnel = false;
        if (scene == "changed") fake->wired = true;
        if (scene == "close") fake->block_next = true;
        if (scene == "expired") {
            auto expired = first;
            expired.checked_at = AppController::wall_now() - kReportFreshSeconds;
            app.preflight_login(expired);
            auto stale = first;
            ++stale.report_revision;
            app.preflight_login(stale);
        } else if (scene == "ordinary") app.connect();
        else app.preflight_login(first, scene == "partial" ? AppController::LoginOrigin::tray : AppController::LoginOrigin::panel);
        if (scene == "close") {
            wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
            check(fake->capture_waiting && app.cancel_pending_panel_login(), "panel close cancels the pending preflight");
            fake->release_capture();
        }
        const bool refused = scene == "expired" || scene == "close" || scene == "tunnel";
        const bool login = scene == "partial" || scene == "campus" || scene == "timeout";
        const bool ordinary = scene == "ordinary";
        drain(app, [&] {
            return !app.worker_active() && !app.system_connectivity_running() &&
                (refused ? scene == "expired" || fake->captures_completed > captures : fake->probes > 1);
        });
        const auto after = app.snapshot();
        check(!after.busy && !after.submission_pending && !fake->capture_timed_out &&
            fake->captures == captures + (scene == "expired" ? 0 : 1) &&
            fake->websites == (refused || ordinary ? 1 : 2) && fake->quick == (ordinary ? 1 : 0) &&
            fake->probes == (refused ? 1 : login ? 3 : 2) && fake->attempts == (login ? 1 : 0) &&
            after.offer_forced_login == ordinary && (after.epoch != first.epoch) == (scene == "changed") &&
            after.probe_mode == ProbeMode::quick && app.settings().probe == ProbeMode::quick &&
            fake->files.at(L"settings.json") == original_settings &&
            app.system_checked_mode() == (ordinary ? ProbeMode::quick : ProbeMode::complete) &&
            after.last_report && after.last_report->mode == (ordinary ? ProbeMode::quick : ProbeMode::complete),
            ("partial preflight preserves scope, original consent, preference and submission count: " + scene).c_str());
        app.shutdown();
        check(!fake->evidence().network_calls && !fake->evidence().vault_accesses &&
            !fake->evidence().production_storage_accesses && !fake->evidence().fake_wifi_calls,
            "preflight uses only the injected service, memory and account");
    }
}
}

template<class Check> void run_manual_network_refresh_runtime_tests(Check& check) {
    using namespace szu;
    using namespace szu::app;
    using manualnetworkruntime::Fake;
    manualnetworkruntime::verify_preflight(check);
    for (const bool once : {false, true}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start();
        const auto settings = fake->files[L"settings.json"];
        fake->wired = true; fake->block_next = true;
        if (once) app.login_once(); else app.connect();
        wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
        app.connect(); app.login_once();
        check(fake->capture_off_ui && app.snapshot().busy &&
            app.snapshot().status == EngineStatus::checking && fake->captures == 2 && fake->probes == 0 && fake->attempts == 0,
            "manual and one-time login first capture the current physical network off the UI thread, with busy/cancel state and no duplicate queue");
        fake->release_capture();
        manualnetworkruntime::drain(app, [&] { return fake->probes > 0 && app.last_checked(); });
        check(fake->attempts == 0 && !fake->submitted && !app.snapshot().online &&
            app.snapshot().authentication_route == std::optional<physical::Route>(Fake::route(true)) &&
            app.network().access == "ethernet" && fake->files[L"settings.json"] == settings,
            "a missed notification refreshes the physical cable and checks it without transferring manual consent from Wi-Fi");
        if (once) app.login_once(); else app.connect();
        manualnetworkruntime::drain(app, [&] { return fake->submitted.load(); });
        check(!fake->capture_timed_out && fake->attempts == 1 && fake->submitted_on == "fixture-manual-wired" &&
            app.snapshot().online && app.snapshot().authentication_route == std::optional<physical::Route>(Fake::route(true)) &&
            app.network().access == "ethernet" && fake->files[L"settings.json"] == settings,
            "a fresh explicit action on the cable authenticates its displayed binding exactly once");
        app.shutdown();
        check(fake->evidence().network_calls == 0 && fake->evidence().vault_accesses == 0 &&
            fake->evidence().production_storage_accesses == 0 && fake->evidence().fake_wifi_calls == 0,
            "manual freshness regression uses only fake credentials, isolated memory and injected transport");
    }
    for (const bool force : {false, true}) for (const std::string change : {"edit", "revert", "replace", "save", "close", "pause", "revoke"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services), {},
            [](HWND, const std::wstring&, const std::wstring&) { return true; });
        app.start();
        app.set_draft("fixture-a", "fixture-secret-a");
        if (force) {
            fake->online = true;
            app.connect();
            manualnetworkruntime::drain(app, [&] { return app.snapshot().offer_forced_login; });
        }
        const int before = fake->probes, captures = fake->captures;
        fake->block_next = true;
        if (force) app.force_login(); else app.login_once();
        wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
        check(fake->capture_waiting && app.snapshot().busy, "manual consent reaches a blocked capture before admission");
        if (change == "edit") app.set_draft("fixture-b", "fixture-secret-b");
        else if (change == "revert") app.discard_draft();
        else if (change == "pause") app.pause();
        else if (change == "revoke") app.revoke_trust();
        else if (change == "replace") {
            app.set_draft("fixture-b", "fixture-secret-b");
            app.set_draft("fixture-a", "fixture-secret-a");
        } else if (change == "save") {
            check(app.save_account() == ConnectionEngine::SaveResult::saved, "explicit save changes the consent generation");
        } else {
            check(app.cancel_pending_manual_login() && !app.cancel_pending_manual_login() && !app.snapshot().busy,
                  "closing releases only an unadmitted manual action and is idempotent");
        }
        fake->release_capture();
        manualnetworkruntime::drain(app, [&] { return fake->captures_completed > captures; });
        app.shutdown();
        check(!fake->capture_timed_out && fake->probes == before && fake->attempts == 0 &&
            fake->evidence().fake_auth_submissions == 0 && fake->evidence().network_calls == 0,
            "draft changes, revocation, pause and window closure reject both manual and confirmed forced login");
    }
    for (const std::string change : {"cancel", "signal", "refresh", "sleep", "area", "mode", "delete", "shutdown"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start();
        const auto memory = fake->files[L"network-memory.json"];
        fake->wired = true; fake->block_next = true; app.connect();
        wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
        if (change == "cancel") app.cancel();
        else if (change == "signal") app.on_network_signal();
        else if (change == "refresh") { fake->wired = false; app.refresh_environment(); }
        else if (change == "sleep") app.on_suspend();
        else if (change == "area") app.set_area(CampusArea::dormitory);
        else if (change == "mode") app.set_mode(MonitoringMode::observe);
        else if (change == "delete") app.delete_account();
        if (change == "shutdown") {
            std::thread release([&] { std::this_thread::sleep_for(std::chrono::milliseconds(10)); fake->release_capture(); });
            app.shutdown(); release.join();
        } else {
            fake->release_capture();
            manualnetworkruntime::drain(app, [&] { return fake->captures_completed >= (change == "refresh" ? 3 : 2); });
            app.shutdown();
        }
        check(!fake->capture_timed_out && fake->probes == 0 && fake->discoveries == 0 && fake->attempts == 0 &&
            fake->files[L"network-memory.json"] == memory && !app.snapshot().online,
            "cancel, network notification/refresh, sleep, area/mode change, account deletion and shutdown discard a late manual capture before any request");
    }
    {
        auto services = std::make_unique<Fake>("recover"); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start(); app.pause();
        const auto before = app.snapshot(); const auto due = app.next_check();
        fake->block_next = true; app.connect(); wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
        app.on_timer(kTimerAuto); app.on_changed();
        check(app.next_check() == due && app.snapshot().paused == before.paused && app.snapshot().holds.size() == before.holds.size() &&
            fake->probes == 0, "waiting for manual capture does not advance an existing monitoring deadline or release pause/holds");
        app.cancel(); fake->release_capture(); manualnetworkruntime::drain(app, [&] { return fake->captures_completed == 2; });
        check(app.next_check() == due && fake->attempts == 0, "cancelled fresh capture preserves the prior deadline without automatic authentication");
        app.shutdown();
    }
    for (const bool read_only : {false, true}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        AppController app(nullptr, read_only ? RuntimeMode::observeOnly : RuntimeMode::normal, std::move(services)); app.start();
        const auto memory = fake->files[L"network-memory.json"];
        fake->fail_capture = !read_only; fake->wired = true; app.connect();
        manualnetworkruntime::drain(app, [&] { return fake->captures_completed == 2; });
        check(fake->attempts == 0 && fake->files[L"network-memory.json"] == memory &&
            (read_only ? fake->probes > 0 : fake->probes == 0),
            "read-only manual freshness never authenticates or saves memory, and capture failure never falls back to the old route");
        if (!read_only) {
            check(app.notice() == "env.identification.readFailed", "manual capture failure has a visible notice even when the old connection was identifiable");
            fake->fail_capture = false; fake->online = true; app.connect();
            manualnetworkruntime::drain(app, [&] { return fake->probes > 0; });
            check(app.notice().empty() && fake->attempts == 0, "a successful new capture clears its own previous failure without forcing authentication");
            app.set_launch(true); const auto unrelated = app.notice();
            const int probes = fake->probes; app.connect();
            manualnetworkruntime::drain(app, [&] { return fake->probes > probes; });
            check(!unrelated.empty() && app.notice() == unrelated, "successful capture does not clear unrelated settings errors");
        }
        app.shutdown();
    }
    using Origin = AppController::LoginOrigin;
    for (const auto origin : {Origin::panel, Origin::settings, Origin::tray}) {
        for (const auto closing : {Origin::panel, Origin::settings, Origin::tray}) {
            auto services = std::make_unique<Fake>(); auto* fake = services.get();
            AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start();
            fake->block_next = true;
            app.login_once(origin);
            wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
            app.connect(origin == Origin::panel ? Origin::settings : Origin::panel);
            const bool cancelled = app.cancel_pending_panel_login(closing);
            const bool withdrawn = closing == origin && origin != Origin::tray;
            fake->release_capture();
            manualnetworkruntime::drain(app, [&] {
                return withdrawn ? fake->captures_completed > 1 : fake->attempts == 1;
            });
            check(cancelled == withdrawn && !fake->capture_timed_out && !app.snapshot().busy &&
                fake->attempts == (withdrawn ? 0 : 1) && (!withdrawn || !fake->probes),
                "closing one view only withdraws its own queued action and never a tray command");
            app.shutdown();
        }
        for (const std::string phase : {"dialog", "forcedCapture"}) {
            auto services = std::make_unique<Fake>(); auto* fake = services.get();
            const bool tray = origin == Origin::tray;
            AppController* owner = nullptr;
            bool cancelled = false;
            AppController app(nullptr, RuntimeMode::normal, std::move(services), {},
                [&](HWND, const std::wstring&, const std::wstring&) {
                    if (phase == "dialog") cancelled = owner->cancel_pending_panel_login(origin);
                    return true;
                });
            owner = &app;
            app.start();
            fake->online = true; app.connect();
            manualnetworkruntime::drain(app, [&] { return fake->probes > 0; });
            const int before = fake->probes, captures = fake->captures;
            fake->block_next = phase != "dialog";
            app.force_login(origin);
            if (phase != "dialog") {
                wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
                app.connect(tray ? Origin::panel : Origin::tray);
                cancelled = app.cancel_pending_panel_login(origin);
                fake->release_capture();
            }
            manualnetworkruntime::drain(app, [&] {
                return tray ? fake->attempts == 1 : phase == "dialog" || fake->captures_completed > captures;
            });
            check(cancelled != tray && !app.cancel_pending_panel_login(origin) && !fake->capture_timed_out &&
                fake->attempts == (tray ? 1 : 0) && (tray || before == fake->probes) && !app.snapshot().busy,
                "closing a panel invalidates only its own pending login; a duplicate cannot change origin");
            app.shutdown();
        }
    }
    {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start();
        const auto stored = fake->files[L"settings.json"];
        fake->fail_write = true;
        check(!app.set_area(CampusArea::dormitory) && app.settings().area == CampusArea::teaching &&
            app.snapshot().area == CampusArea::teaching && fake->files[L"settings.json"] == stored &&
            app.notice() == "error.writeFailed" && !fake->attempts,
            "failed area save keeps the previous engine, displayed and persisted area without a login");
        fake->fail_write = false;
        check(app.set_area(CampusArea::dormitory) && app.settings().area == CampusArea::dormitory &&
            app.snapshot().area == CampusArea::dormitory && fake->files[L"settings.json"] != stored && !fake->attempts,
            "a durable area change is published to the engine only after a successful write");
        app.shutdown();
    }
    for (const bool automatic : {false, true}) {
        auto services = std::make_unique<Fake>(automatic ? "recover" : "manual"); auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services)); app.start();
        fake->online = automatic;
        fake->block_probe = true;
        if (automatic) app.on_timer(kTimerAuto);
        else app.login_once(Origin::settings);
        wifiruntime::wait_for([&] { app.on_changed(); return fake->probe_waiting.load(); });
        const bool active = fake->probe_waiting && app.snapshot().busy;
        const bool cancelled = app.cancel_pending_panel_login() || app.cancel_pending_panel_login(Origin::settings) ||
            app.cancel_pending_panel_login(Origin::tray);
        fake->release_capture();
        manualnetworkruntime::drain(app, [&] { return app.last_checked().has_value(); });
        check(active && !cancelled && !fake->capture_timed_out && !app.snapshot().busy && app.snapshot().online &&
            fake->attempts == (automatic ? 0 : 1),
            "closing views leaves admitted automatic checks and manual logins running");
        app.shutdown();
    }
    for (const std::string phase : {"fresh", "before", "dialog", "capture", "future"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get(); fake->online = true;
        const double start = AppController::wall_now();
        std::atomic<double> wall{start};
        int prompts = 0;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), {},
            [&](HWND, const std::wstring&, const std::wstring&) {
                ++prompts;
                if (phase == "dialog") wall = start + 300;
                return true;
            }, {}, {}, [&] { return wall.load(); });
        app.start(); app.connect();
        manualnetworkruntime::drain(app, [&] { return fake->probes > 0; });
        const int probes = fake->probes, captures = fake->captures;
        wall = start + (phase == "before" ? 300 : phase == "future" ? -1 : 299);
        fake->block_next = phase == "capture";
        app.force_login();
        if (phase == "capture") {
            wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
            wall = start + 300;
            fake->release_capture();
        }
        const bool allowed = phase == "fresh";
        manualnetworkruntime::drain(app, [&] { return !allowed || fake->attempts == 1; });
        const auto state = app.snapshot();
        check(prompts == ((phase == "before" || phase == "future") ? 0 : 1) &&
            fake->captures == captures + (allowed || phase == "capture" ? 1 : 0) &&
            !fake->capture_timed_out && !state.busy && !state.submission_pending &&
            (allowed ? fake->attempts == 1 && fake->evidence().fake_auth_submissions == 1 :
                fake->attempts == 0 && fake->probes == probes && !state.offer_forced_login && !state.cooldown_remaining),
            "a forced login checks the original evidence before the dialog, after confirmation and on physical recapture");
        app.shutdown();
    }
    for (const std::string change : {"none", "decline", "dialogNetwork", "captureNetwork", "dialogReport",
                                     "dialogDraft", "dialogRevert", "dialogClose"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get(); fake->online = true;
        AppController* owner = nullptr;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), {},
            [&](HWND, const std::wstring&, const std::wstring&) {
                if (change == "decline") return false;
                if (change == "dialogNetwork") { fake->wired = true; owner->refresh_environment(); }
                if (change == "dialogDraft") owner->set_draft("fixture-b", "fixture-secret-b");
                if (change == "dialogRevert") owner->discard_draft();
                if (change == "dialogClose") owner->cancel_pending_manual_login();
                if (change == "dialogReport") {
                    const int probes = fake->probes;
                    owner->check(); manualnetworkruntime::drain(*owner, [&] { return fake->probes > probes; });
                }
                return true;
            });
        owner = &app; app.start(); app.connect();
        manualnetworkruntime::drain(app, [&] { return fake->probes > 0; });
        check(app.snapshot().offer_forced_login && fake->attempts == 0, "force fixture has a completed online report and requires its own explicit confirmation");
        const int captures = fake->captures;
        if (change == "captureNetwork") fake->wired = true;
        app.force_login();
        manualnetworkruntime::drain(app, [&] { return change != "none" || fake->attempts == 1; });
        check(change == "none" ? fake->attempts == 1 && fake->evidence().fake_auth_submissions == 1 : fake->attempts == 0,
            "force confirmation is bound to its original epoch and report; changed dialog/capture contexts never transfer it to a different target");
        check(change == "none" || change == "dialogNetwork" || change == "captureNetwork" || fake->captures == captures,
            "declined or stale confirmation starts no new snapshot or request");
        app.shutdown();
    }
}
