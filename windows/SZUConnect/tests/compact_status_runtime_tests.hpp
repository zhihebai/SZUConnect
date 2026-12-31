#pragma once
#include "../app/compact_status.hpp"
#include "shared_copy.hpp"
#include "design_parity_runtime_tests.hpp"
#include <limits>

namespace compactfixture {
using namespace szu;
using namespace szu::app;

class Probe final : public designparityruntime::Fake {
public:
    explicit Probe(const std::string& mode, bool redirect = false) : Fake(true, mode), campus_redirect(redirect) {
        WebsitePreferences preferences;
        preferences.targets.push_back({"fixture-site", "https://fixture.invalid/hidden-path", true});
        files[L"websites.json"] = *preferences.encode();
    }
    WebsiteCheckResult check_website(const std::string&, bool, const CancelToken&) override {
        ++sites;
        if (timeout) return {"timeout", 0, 0.05, WebsiteRecoverySignal::connectionFailure};
        if (campus_redirect) return {"redirected", 302, 0.05, WebsiteRecoverySignal::campusRedirect};
        return {"accessible", 200, 0.05};
    }
    const bool campus_redirect;
    std::atomic<bool> timeout{false};
    std::atomic<int> sites{0};
};

class MissingAccount final : public wifiruntime::Fake {
public:
    win::CredentialVault::ReadStatus read_credentials(Credentials&) override {
        return win::CredentialVault::ReadStatus::missing;
    }
};

class BlockingProbe final : public designparityruntime::Fake {
public:
    BlockingProbe() : Fake(true, "recover") {}
    std::atomic<bool> release{false};
    std::atomic<int> stopped{0};
    ConnectivityReport probe(ProbeMode mode, const CancelToken& token) override {
        ++probes;
        wifiruntime::wait_for([&] { return release.load(); });
        if (token.cancelled()) ++stopped;
        auto result = ConnectivityReport::simple(true, true);
        result.mode = mode;
        return result;
    }
};

class Radio final : public wifiruntime::Fake {
public:
    wifi::Result recover_wifi(const std::vector<wifi::Network>&, bool, const CancelToken& token) override {
        const auto number = ++calls;
        if (number == 1) {
            token.wait_for(2.0);
            late = token.cancelled();
            return wifi::Result::joined;
        }
        if (number == 2) return wifi::Result::busy;
        if (number == 3) throw std::runtime_error("offline radio failure");
        return wifi::Result::notFound;
    }
    std::atomic<int> calls{0};
    std::atomic<bool> late{false};
};

inline CompactStatus read(const AppController& app, const EngineSnapshot& snapshot, double now = AppController::wall_now()) {
    return compact_status(app, snapshot, status::present(status::input_from(snapshot)), now);
}

template<class Check> void check_timing(Check& check) {
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto infinity = std::numeric_limits<double>::infinity();
    check(compact_fresh(100.0, 399) && !compact_fresh(100.0, 400) && !compact_fresh(200.0, 199) &&
          !compact_fresh(nan, 100) && !compact_fresh(infinity, 100) && !compact_fresh(100, infinity) &&
          !compact_fresh(100, nan) && !compact_fresh(std::nullopt, 100),
          "expiry rejects the exact boundary, future, missing and non-finite clock values");
    check(compact_elapsed(100.25, 160.24) == win::widen(copy::text("compact.state.justNow")) &&
          compact_elapsed(100.25, 160.25) == win::widen(copy::format("compact.state.minutesAgo", {{"count", "1"}})) &&
          compact_elapsed(100.25, 399.99) == win::widen(copy::format("compact.state.minutesAgo", {{"count", "4"}})) &&
          compact_elapsed(100.25, 400.25).empty() && compact_elapsed(100.25, 99).empty() &&
          compact_elapsed(nan, 1).empty() && compact_elapsed(std::nullopt, 2).empty(),
          "relative check time uses whole minutes only during the lifetime of the report");
    check(compact_minute_boundary(100.25, 160.24) == 160.25 && compact_minute_boundary(100.25, 160.25) == 220.25 &&
          compact_minute_boundary(100.25, 340.24) == 340.25 && !compact_minute_boundary(100.25, 340.25) &&
          !compact_minute_boundary(100.25, 400.25) && !compact_minute_boundary(100, infinity),
          "only minute changes before the existing expiration timer need an additional redraw");
    for (const auto runtime : {RuntimeMode::normal, RuntimeMode::observeOnly}) {
        auto services = std::make_unique<Probe>("recover");
        auto* fake = services.get();
        AppController app(nullptr, runtime, std::move(services), [](UINT) { return true; });
        app.start();
        if (runtime == RuntimeMode::normal) app.pause();
        const auto before = app.snapshot();
        const auto settings = fake->files.at(L"settings.json");
        const auto deadline = app.next_check();
        const auto reads = fake->credential_reads.load();
        check(read(app, before).auto_enabled == (runtime == RuntimeMode::normal),
            "observe-only disables the switch while normal mode allows stopping recovery");
        app.check_complete();
        wifiruntime::wait_for([&] {
            app.on_changed();
            return !app.snapshot().busy && app.last_checked() && app.system_checked_at();
        });
        const auto state = app.snapshot();
        const auto full = app.system_probe_display();
        check(state.last_report && state.last_report->mode == ProbeMode::complete &&
            full.report && full.report->mode == ProbeMode::complete && !full.running &&
            fake->probes == 1 && fake->system_probes == 1 && fake->sites == 1 && app.settings().probe == ProbeMode::quick,
            "the one-shot complete check uses the complete scope of both paths and selected sites once");
        check(app.next_check() == deadline && designparityruntime::holds(before) == designparityruntime::holds(state) &&
            state.mode == before.mode && state.trusted == before.trusted && state.remembered == before.remembered &&
            fake->files.at(L"settings.json") == settings && fake->credential_reads == reads &&
            fake->evidence().fake_auth_submissions == 0, "full check preserves preferences, holds, trust and the original automatic deadline");
        if (app.last_checked() && full.stamp) {
            const double first = std::min(*app.last_checked(), *full.stamp);
            const double last = std::max(*app.last_checked(), *full.stamp);
            const auto fresh = read(app, state, last + 299);
            const auto stale = read(app, state, last + 300);
            check(compact_next_expiry(app, last) == first + 300 && !compact_next_expiry(app, last + 300) &&
                fresh.line.position == motion::Position::connected && fresh.line.result &&
                stale.line.position != motion::Position::connected && !stale.line.result && stale.tray_state != "online" &&
                !stale.checked_at && app.next_check() == deadline && fake->probes == 1,
                "expiry withdraws the panel, tray and motion success together without scheduling a new request");
            if (runtime == RuntimeMode::normal)
                check(fresh.offers("resume") && fresh.tray_state == "online" && fresh.auto_paused && !fresh.offers("login"),
                      "a successful network check does not clear a user pause");
            else {
                const auto old = read(app, state, last + 540);
                check(old.headline == "compact.state.expired" && old.elapsed.empty() && !old.checked_at &&
                    old.subtitle == win::widen(copy::format("compact.state.wasOnline", {{"count", "9"}})) &&
                    old.subtitle_refresh == *app.last_checked() + 600 && !read(app, state, last + 3600).subtitle_refresh &&
                    old.tray_state == "idle" && old.line.lift == 0.5 && old.offers("check"),
                    "historical access is never rendered as current evidence after expiration");
            }
        }
        app.check();
        wifiruntime::wait_for([&] {
            app.on_changed();
            return fake->probes == 2 && fake->system_probes == 2 && !app.snapshot().busy && app.system_checked_mode() == ProbeMode::quick;
        });
        const auto next = app.snapshot();
        check(next.last_report && next.last_report->mode == ProbeMode::quick && app.system_checked_mode() == ProbeMode::quick &&
            fake->sites == 1 && app.settings().probe == ProbeMode::quick && app.next_check() == deadline &&
            fake->files.at(L"settings.json") == settings && fake->evidence().fake_auth_submissions == 0,
            "the next ordinary check uses the original quick setting without another site request or submission");
        fake->changed = true;
        app.refresh_environment();
        check(!app.last_checked() && !app.system_checked_at() && !app.snapshot().current_verification_at &&
            !app.snapshot().current_attempt_at && !read(app, app.snapshot()).line.result,
            "a changed physical path clears presentation times and cannot replay the previous successful pulse");
        app.shutdown();
    }
    {
        auto services = std::make_unique<designparityruntime::SystemGate>();
        auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services));
        app.start();
        app.check_complete();
        wifiruntime::wait_for([&] { app.on_changed(); return fake->system_calls == 1 && !app.snapshot().busy && app.last_checked(); });
        const auto waiting = read(app, app.snapshot());
        app.cancel();
        fake->release(10);
        wifiruntime::wait_for([&] { app.on_changed(); return fake->returned == 1; });
        app.shutdown();
        check(fake->cancelled == 1 && !app.system_checked_at() && !app.system_connectivity() &&
            read(app, app.snapshot()).revision != waiting.revision && app.settings().probe == ProbeMode::quick,
            "a late system completion after cancellation loses its version and one-off mode");
        check(waiting.headline == "status.checking.headline" && waiting.tray_state == "busy" &&
            waiting.cancel && waiting.line.busy && waiting.checked_at && !waiting.offers("login"),
            "a completed physical probe cannot announce a finished check while the system path is pending");
    }
}

template<class Check> void check_timer_handoff(Check& check) {
    for (int interruption = 0; interruption < 4; ++interruption) {
        auto services = std::make_unique<BlockingProbe>();
        auto* fake = services.get();
        std::vector<UINT> arms;
        AppController app(nullptr, RuntimeMode::normal, std::move(services),
            [&](UINT wait) { arms.push_back(wait); return true; });
        app.start();
        const auto due = app.next_check();
        app.check_complete();
        wifiruntime::wait_for([&] { return fake->probes == 1 && app.snapshot().busy; });
        for (int i = 0; i < 10; ++i) { app.on_timer(kTimerAuto); app.on_changed(); }
        check(due && !app.next_check() && fake->probes == 1 && arms.size() == 1,
            "the original automatic timer cannot overlap a read-only full check");
        if (interruption == 1) app.on_suspend();
        if (interruption == 2) app.set_mode(MonitoringMode::manual);
        if (interruption == 3) app.pause();
        fake->release = true;
        wifiruntime::wait_for([&] {
            app.on_changed();
            return !app.snapshot().busy && (app.next_check() || interruption == 1 || interruption == 2);
        });
        if (interruption == 1 || interruption == 2) {
            app.on_timer(kTimerAuto); app.on_changed();
            check(!app.next_check() && arms.size() == 1 && fake->probes == 1 && fake->evidence().fake_auth_submissions == 0,
                "sleep and manual mode discard a previously deferred timer");
        } else {
            check(app.next_check() == due && arms.size() == 2 && fake->probes == 1 &&
                app.snapshot().paused == (interruption == 3) && fake->evidence().fake_auth_submissions == 0,
                "one interrupted deadline is restored exactly once without bypassing pause");
            app.on_timer(kTimerAuto);
            wifiruntime::wait_for([&] { app.on_changed(); return fake->probes == 2 && !app.snapshot().busy && app.next_check(); });
            check(fake->probes == 2 && app.next_check() && app.settings().probe == ProbeMode::quick &&
                app.snapshot().paused == (interruption == 3) && fake->evidence().fake_auth_submissions == 0,
                "the next automatic round remains scheduled and obeys the original preference and hold");
        }
        app.shutdown();
    }
    {
        auto services = std::make_unique<BlockingProbe>();
        auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        app.check();
        wifiruntime::wait_for([&] { return fake->probes == 1 && app.snapshot().busy; });
        for (int i = 0; i < 12; ++i) { app.check(); app.check_complete(); }
        check(fake->probes == 1 && !fake->stopped && app.snapshot().busy, "rapid repeat commands cannot cancel or duplicate an active check");
        app.cancel();
        fake->release = true;
        wifiruntime::wait_for([&] { app.on_changed(); return fake->stopped == 1; });
        check(fake->probes == 1 && !app.last_checked() && !app.system_checked_at() && !app.snapshot().last_report &&
            app.settings().probe == ProbeMode::quick && !fake->evidence().fake_auth_submissions,
            "the explicit cancel command rejects the late physical success and clears the independent system display");
        app.shutdown();
    }
    {
        auto services = std::make_unique<Probe>("recover");
        auto* fake = services.get();
        int attempts = 0;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; }, {}, {},
            [&](UINT delay) { ++attempts; return attempts >= 3 && delay == 300; });
        app.start();
        const auto due = app.next_check();
        const auto epoch = app.snapshot().epoch;
        app.on_network_signal();
        check(!app.observing_network() && !app.snapshot().can_trust && !app.trust() && !app.snapshot().can_remember &&
            !app.snapshot().can_verify_campus && attempts == 1, "failed debounce stays closed to trust, remember and verification");
        for (int i = 0; i < 50; ++i) app.on_changed();
        check(attempts == 1 && !fake->probes, "UI messages never spin on network timer allocation failure");
        for (int i = 0; i < 4; ++i) app.on_timer(kTimerWiFi);
        check(attempts == 3 && !app.observing_network() && !fake->probes && app.next_check() == due,
            "maintenance retries allocation only until success without resetting the automatic deadline");
        app.on_timer(kTimerNetwork);
        for (int i = 0; i < 10; ++i) app.refresh_physical_identification();
        app.refresh_environment();
        check(app.observing_network() && app.snapshot().epoch == epoch && app.next_check() == due &&
            !fake->probes && !fake->evidence().fake_auth_submissions,
            "same-attachment refresh and diagnostics cannot start a premature login or advance the scheduled check");
        app.shutdown();
    }
}

class PartialBase final : public designparityruntime::Fake {
public:
    PartialBase() : Fake(true, "manual") {}
    ConnectivityReport probe(ProbeMode mode, const CancelToken&) override {
        ++probes;
        auto report = ConnectivityReport::simple(true, false);
        report.mode = mode;
        report.microsoft.state = EndpointState::timeout;
        return report;
    }
};

template<class Check> void check_partial_preflight(Check& check) {
    auto services = std::make_unique<PartialBase>();
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    app.check_complete();
    wifiruntime::wait_for([&] {
        app.on_changed();
        return !app.snapshot().busy && app.last_checked() && app.system_checked_at() && !app.system_connectivity_running();
    });
    auto state = app.snapshot();
    check(state.last_report && state.last_report->campus_recoverable_partial() &&
        state.last_report->microsoft.state == EndpointState::timeout && state.last_report->apple.succeeded(),
        "complete probe classifies a failed physical endpoint as partial");
    const auto partial = read(app, state);
    check(compact_can_preflight(app, state) && !compact_can_force(app, state) &&
        partial.offers("login") && partial.action_label == "action.partialLogin" &&
        partial.subtitle == partial.network && partial.headline == "compact.state.partial" &&
        partial.tray_state == "attention" && partial.line.position == motion::Position::uncertain,
        "a completed physical check with one failed base endpoint permits only a fresh preflight");
    {
        PartialBase base;
        std::atomic<int> sites{0};
        InternetCheckService service(base,[&](const std::string&,bool,const CancelToken&) {
            ++sites;
            return WebsiteCheckResult{"timeout",0,1.0,WebsiteRecoverySignal::connectionFailure};
        });
        auto automatic = state;
        automatic.mode = MonitoringMode::recover;
        for (bool enabled : {false,true}) {
            check(service.configure({{"fixture-site","https://fixture.invalid/",enabled}},true),
                "configure the optional site for the automatic base check");
            automatic.last_report = service.probe_with_scope(ProbeMode::complete,CancelToken{},true,false);
            const auto shown = read(app,automatic);
            check(automatic.last_report->websites_deferred && !sites && compact_can_preflight(app,automatic) &&
                !compact_can_force(app,automatic) && shown.offers("login") && shown.action_label == "action.partialLogin",
                "deferring optional sites cannot hide a finished partial base check");
        }
        for (const auto endpoint : {EndpointState::notCompleted,EndpointState::cancelled,EndpointState::success}) {
            automatic.last_report->microsoft.state = endpoint;
            check(!compact_can_preflight(app,automatic) && !read(app,automatic).offers("login"),
                "deferred sites and incomplete or healthy base checks never suggest sign-in");
        }
        automatic.last_report->websites_deferred = false;
        automatic.last_report->campus_recovery_evidence = false;
        automatic.last_report->recovery_evidence = true;
        check(!read(app,automatic).offers("login") && !compact_can_force(app,automatic),
            "a website connection failure alone cannot become a campus login prompt");
    }
    {
        auto post = state;
        post.mode = MonitoringMode::recover;
        post.last_attempt = LoginAttempt{};
        post.last_attempt->outcome = Outcome::success;
        post.current_attempt_at = post.checked_at;
        post.cooldown_remaining = 83;
        post.status = EngineStatus::online;
        post.busy = true;
        post.busy_kind = OperationKind::automatic;
        const auto interim = read(app, post);
        check(interim.tray_state == "busy" && interim.headline == "compact.state.validating" &&
              interim.line.position != motion::Position::connected, "an in-flight partial result is still being verified");
        post.busy = false;
        post.busy_kind.reset();
        for (const auto endpoint : {EndpointState::timeout,EndpointState::redirect,EndpointState::dns}) {
            post.last_report->microsoft.state = endpoint;
            post.last_report->microsoft.authentication_required = endpoint == EndpointState::redirect;
            const auto result = read(app, post);
            check(result.headline == "compact.state.partial" && result.tray_state == "attention" &&
                  !result.offers("login"), "an accepted login and a single passing endpoint cannot show full recovery");
        }
        post.last_report->microsoft.authentication_required = false;
        post.last_report->microsoft.state = EndpointState::success;
        post.last_report->websites_deferred = true;
        check(read(app, post).tray_state == "online", "pending optional checks do not block a confirmed base connection");
    }
    state.cooldown_remaining = 30;
    check(!compact_can_preflight(app, state) && !read(app, state).offers("login"),
        "a partial check does not bypass cooldown");
    state.cooldown_remaining.reset();
    state.status = EngineStatus::cancelled;
    check(!compact_can_preflight(app, state) && !read(app, state).offers("login"),
        "a cancelled partial check does not authorize login");
    check(fake->evidence().fake_auth_submissions == 0, "partial results alone never send a login");
    app.shutdown();
}

template<class Check> void check_website_path_preflight(Check& check) {
    auto services = std::make_unique<Probe>("manual", true);
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    const auto complete = [&] {
        const auto before = fake->sites.load();
        app.check_complete();
        wifiruntime::wait_for([&] {
            app.on_changed();
            return fake->sites > before && !app.snapshot().busy && app.last_checked() &&
                app.system_checked_at() && !app.system_connectivity_running();
        });
        return app.snapshot();
    };
    const auto original = complete();
    check(original.last_report && original.last_report->all_passed() && original.last_report->campus_recoverable_partial() &&
        compact_can_preflight(app, original) && read(app, original).offers("login") && !compact_can_force(app, original),
        "a fresh campus redirect from an optional site may suggest a normal preflight");
    app.on_network_signal();
    app.on_timer(kTimerNetwork);
    app.on_changed();
    const auto unchanged = app.snapshot();
    const auto invalidated = app.internet_report();
    const auto visible = read(app, unchanged);
    check(app.observing_network() && unchanged.epoch == original.epoch && unchanged.checked_at == original.checked_at &&
        invalidated && invalidated->websites_deferred && !compact_can_preflight(app, unchanged) &&
        !visible.offers("login") && visible.detail == "compact.state.sitesDeferred",
        "a website path change withdraws the old redirect without discarding the physical results");
    const auto renewed = complete();
    check(renewed.epoch == original.epoch && compact_can_preflight(app, renewed) &&
        read(app, renewed).offers("login") && fake->sites == 2 && !fake->evidence().fake_auth_submissions,
        "a new complete check restores a current suggestion without submitting credentials");
    fake->timeout = true;
    const auto timed = complete();
    const auto result = app.internet_report();
    const auto expired_site = read(app, timed);
    check(result && result->websites.size() == 1 && result->websites.front().result.state == "timeout" &&
        timed.last_report && timed.last_report->website_only_issues(),
        "a selected site timeout is published as a current website-only issue");
    check(expired_site.headline == "compact.state.online" && expired_site.tray_state == "online",
        "a selected site timeout preserves public availability");
    check(expired_site.subtitle == win::widen(copy::format("compact.state.notResponding", {{"name", "fixture.invalid"}})),
        "a selected site timeout names only the host");
    check(!expired_site.offers("login") && !fake->evidence().fake_auth_submissions,
        "a selected site timeout never triggers a login");
    app.shutdown();
}

template<class Check> void check_dual_links(Check& check) {
    class Dual final : public designparityruntime::Fake {
    public:
        Dual() : Fake(true, "manual") {}
        win::NetworkSnapshot capture_network() override {
            auto result = Fake::capture_network();
            auto second = route();
            second.interface_key = second.identity = "fixture-wifi";
            second.interface_index = 22;
            second.interface_luid = 22;
            second.is_system_primary = false;
            second.descriptor = {"wifi", {{"gwip", "198.51.100.1"}, {"net", "198.51.100.0/24"}}};
            second.source_ipv4 = "198.51.100.7";
            second.addresses = {second.source_ipv4};
            second.gateway_ipv4 = "198.51.100.1";
            second.dns_servers = {"198.51.100.53"};
            result.path.physical_candidates.push_back(second);
            result.path.descriptors.push_back(second.descriptor);
            result.access = "multiple";
            result.current_label.reset();
            return result;
        }
    };
    auto services = std::make_unique<Dual>();
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    app.check();
    wifiruntime::wait_for([&] {
        app.on_changed();
        return !app.snapshot().busy && app.last_checked() && app.system_checked_at() && !app.system_connectivity_running();
    });
    auto current = app.snapshot();
    const auto both = read(app, current);
    check(both.subtitle == win::widen(copy::text("compact.state.usingCable")) && both.secondary.empty(),
          "a successful physical report labels the single system primary, without claiming another login");
    current.authentication_route.reset();
    const auto ambiguous = read(app, current);
    check(ambiguous.subtitle == win::widen(copy::text("compact.state.bothLinks")) &&
          ambiguous.secondary == win::widen(copy::text("compact.state.unknownRoute")) && !ambiguous.offers("login"),
          "missing dual attachment identity opens details without guessing a login route");
    current.authentication_route = app.network().path.physical_candidates.back();
    current.status = EngineStatus::offline;
    current.last_report = ConnectivityReport::simple(false, false);
    current.online = false;
    current.last_report->apple.state = EndpointState::redirect;
    current.last_report->apple.campus_area_hint = CampusPortalHint::teaching;
    const auto redirect = read(app, current);
    check(redirect.system_only && redirect.secondary.empty() && !redirect.offers("login"),
          "a redirect without explicit sign-in evidence cannot label the other attachment logged out");
    current.last_report->apple.authentication_required = true;
    const auto required = read(app, current);
    check(required.system_only && required.dual && !required.secondary.empty() && required.secondary != both.subtitle &&
          !required.offers("login") && !required.offers("allow") && !fake->evidence().fake_auth_submissions,
          "fresh physical sign-in evidence can open details but cannot authorize a system-only login");
    current.tunnel = true;
    const auto tunnel = read(app, current);
    check(tunnel.system_only && tunnel.secondary.empty() && tunnel.subtitle == win::widen(copy::text("compact.state.bothLinks")) &&
          !tunnel.offers("login"), "a system tunnel cannot prove which underlying attachment carried the internet traffic");
    app.shutdown();
}

template<class Check> void check_actions(Check& check) {
    check_partial_preflight(check);
    check_website_path_preflight(check);
    check_dual_links(check);
    auto services = std::make_unique<Probe>("manual");
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    app.check();
    wifiruntime::wait_for([&] {
        app.on_changed();
        return !app.snapshot().busy && app.last_checked() && app.system_checked_at();
    });
    const auto base = app.snapshot();
    const auto before = fake->writes.load();
    const auto daily = read(app, base);
    check(daily.headline == "compact.state.online" && daily.tone == "success" && daily.tray_state == "online" &&
        daily.network == L"Fixture laboratory cable" && daily.subtitle == daily.network && daily.actions.empty() &&
        daily.line.attachment == base.epoch && daily.line.lift == 1 && daily.refresh_enabled,
        "normal status uses a local display label and a single fresh online result");
    auto state = base;
    state.busy = true;
    state.status = EngineStatus::checking;
    const auto checking = read(app, state);
    check(checking.headline == "status.checking.headline" && checking.tray_state == "busy" &&
        checking.line.probing && checking.cancel && checking.checked_at == daily.checked_at &&
        !checking.refresh_enabled && checking.actions.empty(),
        "a fresh previous result keeps its timestamp during a new check without announcing success");
    state = base;
    state.multiple_networks = true;
    check(read(app, state).subtitle == win::widen(copy::text("env.access.multiple")),
        "two active physical connections are not described as one known network");
    state.multiple_networks = false;
    state.last_report->mode = ProbeMode::complete;
    state.last_report->complete_result = CompleteCheckResult::partial;
    state.offer_forced_login = true;
    check(!compact_can_force(app, state) && !read(app, state).offers("login"),
        "a custom website failure alone never makes forced login a suggested remedy");
    state.last_report->websites_deferred = true;
    check(!compact_can_force(app, state) && !read(app, state).offers("login") &&
        read(app, state).detail != "compact.state.sites", "deferred sites cannot masquerade as a failure or a request to log in");
    state = base;
    state.last_report->mode = ProbeMode::quick;
    state.last_report->microsoft.state = EndpointState::notCompleted;
    check(read(app, state).subtitle == daily.network && !read(app, state).offers("login"),
        "a quick first success is not labeled as a failed peer");
    state.last_report->microsoft.state = EndpointState::timeout;
    check(read(app, state).subtitle == daily.network && !read(app, state).offers("login"),
        "one failed base endpoint belongs in details and cannot replace the network name");
    state = base;
    state.mode = MonitoringMode::recover;
    state.paused = true;
    state.holds = {{HoldReason::userPaused, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::user, {}}};
    const auto user_pause = read(app, state);
    check(user_pause.offers("resume") && user_pause.headline == "compact.state.online" &&
        !user_pause.protected_online && user_pause.subtitle == win::widen(copy::text("compact.state.paused")) &&
        user_pause.tray_state == "online" && user_pause.tone == "paused" && user_pause.auto_paused,
        "online availability and an explicit user pause remain visible together");
    const auto shows_available = [&](const CompactStatus& status) {
        return status.protected_online && status.auto_paused && status.headline == "compact.state.online" &&
            status.subtitle == win::widen(copy::text(status.detail));
    };
    state.holds.push_back({HoldReason::security, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}});
    const auto mixed = read(app, state);
    check(!mixed.offers("resume") && !mixed.offers("releaseTLS") && mixed.tray_state == "online" &&
        mixed.line.position == motion::Position::connected, "mixed holds never enable a generic release");
    state.recovery_write_failed = state.recovery_unreadable = true;
    check(read(app, state).detail == "compact.state.journalShort" && !read(app, state).offers("resume") &&
        read(app, state).offers("guard") && read(app, state).refresh_enabled && read(app, state).tray_state == "online",
        "unreadable recovery state cannot be reset from the panel");
    check(shows_available(read(app, state)), "protected storage failures retain online availability in readable text");
    state = base;
    state.offer_forced_login = true;
    state.recovery_write_failed = true;
    check(!compact_can_force(app, state) && read(app, state).detail == "compact.state.writeFailed" &&
        read(app, state).offers("complete"), "manual mode cannot force a login across a failed recovery write");
    for (const auto reason : {HoldReason::security, HoldReason::credentials, HoldReason::uncertain}) {
        state = base;
        state.mode = MonitoringMode::recover;
        state.paused = true;
        state.pause_reason = reason;
        state.holds = {{reason, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}}};
        const auto guarded = read(app, state);
        check(guarded.tray_state == "online" && guarded.tone == (reason == HoldReason::uncertain ? "warning" : "danger") &&
            guarded.offers(reason == HoldReason::credentials ? "update" : "complete") && !guarded.offers("resume") &&
            !guarded.offers("login") && guarded.line.position == motion::Position::connected,
            "a working public connection cannot turn a protected login into a user pause or a generic success");
        check(shows_available(guarded), "a protected login reports current physical availability alongside the original advice");
        auto stale = state;
        stale.checked_at = AppController::wall_now() - 301;
        const auto expired = read(app, stale);
        const auto problem = reason == HoldReason::uncertain ? "compact.state.sent" :
            reason == HoldReason::credentials ? "compact.state.rejected" : "compact.state.security";
        check(expired.subtitle == win::widen(copy::text(problem)) && !expired.offers("resume") && expired.auto_paused &&
            !expired.system_only && !expired.protected_online,
            "a system-only success cannot validate stale physical availability during a hold");
        if (reason == HoldReason::security) {
            state.can_recheck_tls = true;
            check(read(app, state).offers("verify") && read(app, state).tray_state == "online" &&
                read(app, state).detail == "compact.state.pastSecurity",
                "a TLS recheck is separate from a currently usable public connection");
            state.can_release_tls = true;
            check(read(app, state).offers("releaseTLS") && read(app, state).tray_state == "online" &&
                read(app, state).auto_paused, "a TLS release still needs separate confirmation");
            check(shows_available(read(app, state)), "a verified TLS release still separates physical access from automatic login");
        }
    }
    state = base;
    state.online = false;
    state.last_report = ConnectivityReport::simple(false, false);
    state.last_report->apple.state = state.last_report->microsoft.state = EndpointState::timeout;
    state.diagnosis = Diagnosis::timeout;
    state.status = EngineStatus::offline;
    const auto system = read(app, state);
    check(system.system_only && system.dual && system.headline == "env.systemOnline.title" && system.tray_state == "online" &&
        system.line.position == motion::Position::connected &&
        !system.offers("login") && !system.offers("allow"), "system-path success is display-only when the bound path failed");
    auto unconfirmed = state;
    unconfirmed.status = EngineStatus::unconfirmed;
    unconfirmed.required_campus_confirmed = false;
    unconfirmed.can_verify_campus = true;
    unconfirmed.required_campus_verification = Discovery::unconfirmed;
    unconfirmed.last_discovery = CampusDiscovery{};
    unconfirmed.last_discovery->issue = CampusVerificationIssue::connection;
    const auto retry = read(app, unconfirmed);
    check(retry.system_only && retry.dual && retry.line.position == motion::Position::connected &&
        retry.detail == "campus.verify.connectionHint" && retry.offers("verify") && !retry.offers("login"),
        "system access cannot conceal a failed campus preflight or stand in for authentication");
    app.cancel();
    const auto failed = read(app, state);
    check(failed.headline == "compact.state.offline" && failed.tray_state == "attention" &&
        failed.offers("check") && !failed.offers("login") && failed.line.position == motion::Position::uncertain,
        "public timeouts alone cannot offer campus login");
    state.last_report->apple.state = EndpointState::redirect;
    state.diagnosis = Diagnosis::portal;
    check(!read(app, state).offers("login"), "a generic redirect cannot ask for a campus account");
    state.last_report->apple.campus_area_hint = CampusPortalHint::teaching;
    state.last_report->apple.authentication_required = true;
    check(read(app, state).offers("login"), "a current portal signal allows the explicit login action");
    {
        auto repaired = state;
        repaired.mode = MonitoringMode::recover;
        repaired.paused = true;
        repaired.pause_reason = HoldReason::security;
        repaired.recovery_repaired = true;
        repaired.holds = {{HoldReason::security, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}}};
        repaired.cooldown_remaining = 90;
        const auto wait = read(app, repaired);
        check(wait.detail == "compact.recovery.wait" && !wait.offers("login") && !wait.offers("resume") &&
            !wait.offers("releaseTLS") && wait.refresh_enabled, "rebuilding the journal preserves the login delay");
        repaired.cooldown_remaining.reset();
        const auto manual = read(app, repaired);
        check(manual.offers("login") && manual.detail == "compact.recovery.verify" && !manual.offers("resume") &&
            !manual.offers("releaseTLS"), "only an explicit login may lift the temporary repair protection");
        auto partial = repaired;
        partial.online = true;
        partial.status = EngineStatus::online;
        partial.last_report->mode = ProbeMode::complete;
        partial.last_report->microsoft.state = EndpointState::success;
        partial.last_report->complete_result = CompleteCheckResult::partial;
        check(read(app, partial).offers("login") && !compact_can_force(app, partial),
            "a current physical campus redirect can coexist with a working public endpoint after repair");
        partial.last_report->apple.authentication_required = false;
        check(!read(app, partial).offers("login") && read(app, partial).detail == "compact.recovery.whenNeeded",
            "a generic redirect never authorizes the post-repair manual login");
        partial.last_report->apple.authentication_required = true;
        partial.last_report->mode = ProbeMode::quick;
        check(!read(app, partial).offers("login"), "partial quick results cannot stand in for a full preflight");
        partial.last_report->mode = ProbeMode::complete;
        partial.authentication_route.reset();
        check(!read(app, partial).offers("login"), "missing physical binding cannot be replaced by a system path");
        repaired.unsaved_changes = true;
        check(read(app, repaired).offers("account") && !read(app, repaired).offers("login") &&
            read(app, repaired).detail == "compact.home.finishDraft", "pending edits do not bypass the saved account check");
        repaired.unsaved_changes = false;
        repaired.has_saved = false;
        check(read(app, repaired).offers("account") && read(app, repaired).detail == "ready.account.missing",
            "a missing account requires saving before verification");
        repaired.has_saved = true;
        repaired.mode = MonitoringMode::observe;
        check(!read(app, repaired).offers("login") && read(app, repaired).detail == "compact.recovery.manual",
            "checking-only mode cannot sign in after repair");
        repaired.mode = MonitoringMode::recover;
        repaired.holds.push_back({HoldReason::credentials, CampusArea::teaching, repaired.generation, std::nullopt,
                                  HoldOrigin::candidate, {}});
        check(!read(app, repaired).offers("login") && !read(app, repaired).offers("resume") &&
            read(app, repaired).offers("update"),
            "a second hold is not covered by the repair authorization");
        repaired.holds.back().reason = HoldReason::uncertain;
        check(read(app, repaired).headline == "compact.state.uncertain" && !read(app, repaired).offers("login"),
            "a pending submission never looks like a TLS failure or a fresh login after repair");
    }
    state.paused = true;
    check(!read(app, state).offers("login") && !read(app, state).offers("resume"),
          "a pause continues to gate manual login after switching off automation");
    state.paused = false;
    state.has_saved = false;
    check(read(app, state).offers("loginForm"), "a missing account opens a form without changing the connection");
    state.mode = MonitoringMode::observe;
    check(read(app, state).offers("account") && !read(app, state).offers("loginForm"),
        "observe mode requires a separate mode choice before credentials can be submitted");
    state.mode = MonitoringMode::recover;
    state.has_saved = true;
    state.remembered = false;
    state.trusted = false;
    state.can_trust = state.can_remember = true;
    state.status = EngineStatus::needsTrust;
    state.auto_login = AutoLoginState::needsTrust;
    const auto asking = read(app, state);
    const auto declined = compact_status(app, state, status::present(status::input_from(state)), AppController::wall_now(), state.epoch);
    check(asking.asking && asking.offers("deny") && asking.offers("once") && asking.offers("allow") &&
        asking.headline == "compact.state.offline" && asking.question.find(asking.network) != std::wstring::npos &&
        asking.explanation == win::widen(copy::text("compact.state.confirmSchool")) &&
        !declined.asking && !declined.offers("login") && !declined.offers("once"), "declining trust suppresses this epoch's prompt only");
    state.status = EngineStatus::unconfirmed;
    state.conflicting_campus_hints = true;
    const auto area = read(app, state);
    check(area.offers("teaching") && area.offers("dormitory") && !area.offers("allow") && !area.offers("login") &&
        area.headline == "compact.state.offline" && area.detail == "compact.state.chooseBeforeLogin" &&
        area.question == win::widen(copy::text("compact.state.areaQuestion")) &&
        area.explanation == win::widen(copy::text("compact.state.conflict")),
        "conflicting current hints require an explicit area selection");
    {
        auto reachable = state;
        reachable.conflicting_campus_hints = false;
        reachable.needs_selection = true;
        check(read(app, reachable).explanation == win::widen(copy::text("compact.state.both")) &&
            !read(app, reachable).offers("login"), "two reachable areas require a choice without implying a conflict");
    }
    state.status = EngineStatus::uncertain;
    state.cooldown_remaining = 80.0;
    check(read(app, state).offers("complete") && !read(app, state).offers("teaching"),
        "an uncertain submission outranks a new entry prompt");
    state.status = EngineStatus::security;
    check(read(app, state).offers("complete") && read(app, state).tone == "danger",
        "security failures allow a read-only full check, not a login");
    state.status = EngineStatus::rejected;
    check(read(app, state).offers("update") && !read(app, state).offers("resume"), "credential refusal offers account correction only");
    state.recovery_write_failed = true;
    check(read(app, state).headline == "compact.state.storage" && !read(app, state).offers("update"),
        "failure to record a protected attempt is visible separately from a credential error");
    state.recovery_write_failed = false;
    state.status = EngineStatus::accepted;
    check(read(app, state).line.lift == 0.82 && read(app, state).offers("check"),
        "accepted login retains its independent waiting phase");
    state.status = EngineStatus::coolingDown;
    check(read(app, state).detail == "compact.state.delay" && read(app, state).offers("check") && !read(app, state).offers("login"),
        "cooldown retains a check action without another login");
    auto prior_success = state;
    prior_success.last_attempt = LoginAttempt{};
    prior_success.last_attempt->outcome = Outcome::success;
    prior_success.current_attempt_at = AppController::wall_now() - 21;
    check(read(app, prior_success).headline == "compact.state.wait",
          "a previous successful login is not a pending submission on a later loss");
    auto manual_wait = state;
    manual_wait.mode = MonitoringMode::manual;
    check(read(app, manual_wait).detail == "compact.state.delayManual" && !read(app, manual_wait).offers("login"),
        "manual cooldown makes no promise of an automatic retry");
    state.cooldown_remaining.reset();
    state.conflicting_campus_hints = false;
    state.auto_login = AutoLoginState::ready;
    check(read(app, state).headline != "compact.state.wait", "expired cooldown stops displaying a stale wait");
    state.cooldown_remaining = 80.0;
    state.busy = true;
    state.busy_kind = OperationKind::automatic;
    state.status = EngineStatus::loggingIn;
    state.submission_pending = false;
    check(read(app, state).detail == "compact.state.verification" && read(app, state).line.lift == 0.34,
        "the preflight notification cannot present an account submission before the durable reservation");
    for (const auto& [phase, lift] : {std::pair{EngineStatus::checking, 0.06}, {EngineStatus::discovering, 0.34},
                                     {EngineStatus::loggingIn, 0.64}, {EngineStatus::verifying, 0.9}}) {
        state.status = phase;
        state.submission_pending = phase == EngineStatus::loggingIn;
        const auto reading = read(app, state);
        check(reading.line.lift == lift && reading.line.busy && reading.cancel && reading.offers("cancel") &&
            reading.line.probing == (phase == EngineStatus::checking) && !reading.offers("login"),
            "each live recovery stage maps to a cancellable motion phase");
    }
    state = base;
    state.mode = MonitoringMode::recover;
    Hold scoped; scoped.reason = HoldReason::credentials; scoped.area = CampusArea::teaching;
    state.holds = {scoped};
    const auto limited = read(app, state);
    check(limited.detail == "compact.state.pauseTeaching" && limited.offers("account") && !limited.offers("resume") &&
        limited.headline == "compact.state.online" && limited.tray_state == "online" && limited.tone == "success",
        "one blocked campus area is not described as a global pause");
    state.holds.front().area = CampusArea::dormitory;
    state.area = CampusArea::teaching;
    const auto other_area = read(app, state);
    check(other_area.detail == "compact.state.pauseDormitory" && other_area.tray_state == "online" &&
        other_area.offers("account") && !other_area.offers("resume") && !other_area.offers("login"),
        "an explicit, usable area retains a normal connection and discloses the other area's restriction");
    state.status = EngineStatus::rejected;
    check(read(app, state).tray_state == "online" && read(app, state).offers("update") &&
        read(app, state).detail == "compact.state.pastRejected" && read(app, state).auto_paused,
        "a current rejection still requires attention even if a single area was blocked previously");
    state.status = EngineStatus::offline;
    state.last_report->apple.state = state.last_report->microsoft.state = EndpointState::timeout;
    const auto restricted_offline = read(app, state);
    check(restricted_offline.headline == "compact.state.offline" && restricted_offline.tray_state == "attention" &&
        restricted_offline.offers("account") && !restricted_offline.offers("resume"),
        "a limited area without a public connection does not claim that every area was paused");
    state = base;
    state.can_verify_campus = true;
    state.required_campus_verification = Discovery::unconfirmed;
    state.last_discovery = CampusDiscovery{};
    for (const auto& [issue, key] : {std::pair{CampusVerificationIssue::tls, "campus.verify.tlsHint"},
        {CampusVerificationIssue::dns, "campus.verify.dnsHint"}, {CampusVerificationIssue::connection, "campus.verify.connectionHint"}}) {
        state.last_discovery->issue = issue;
        const auto reading = read(app, state);
        check(reading.offers("verify") && reading.detail == key && reading.line.position == motion::Position::connected,
            "a failed campus-service check preserves internet availability and offers a separate retry");
    }
    check(fake->writes == before && fake->evidence().fake_auth_submissions == 0 && fake->probes == 1 &&
        fake->system_probes == 1, "status mapping does not write user settings, submit credentials or start extra probes");
    app.shutdown();
}

template<class Check> void check_settings(Check& check) {
    {
        auto services = std::make_unique<MissingAccount>();
        auto* fake = services.get();
        fake->files.clear();
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        check(app.should_offer_account() && !app.set_auto_login(true) && !app.next_check() &&
            !fake->files.count(L"settings.json"), "a fresh install offers setup and waits for explicit approval");
        app.dismiss_account_offer();
        check(!app.should_offer_account() && app.settings().tutorial == "none" && !app.next_check(),
            "deferring the account prompt never ends the tutorial or starts a background check");
        app.shutdown();
        auto again = std::make_unique<MissingAccount>();
        again->files = fake->files;
        AppController restarted(nullptr, RuntimeMode::normal, std::move(again));
        restarted.start();
        check(!restarted.should_offer_account(), "the deferred account prompt stays deferred after relaunch");
        restarted.shutdown();
    }
    {
        auto services = std::make_unique<MissingAccount>();
        auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        const auto state = read(app, app.snapshot());
        check(!state.auto_checked && state.auto_enabled && state.auto_needs_account && !app.should_offer_account() &&
            !app.set_auto_login(true), "legacy recovery without a saved account requires configuration");
        app.set_draft("fixture-user", "fixture-password");
        check(!app.set_auto_login(true) && app.save_account() == ConnectionEngine::SaveResult::saved &&
            app.settings().mode == MonitoringMode::observe && app.notice() == "compact.state.checkAuto" &&
            fake->evidence().fake_auth_submissions == 0, "saving a replacement for missing credentials alone cannot silently sign in");
        check(app.set_auto_login(true) && app.notice().empty() && read(app, app.snapshot()).auto_checked,
            "explicit approval after saving enables recovery");
        app.set_draft("fixture-user", "fixture-updated");
        check(!app.set_auto_login(true) && app.save_account() == ConnectionEngine::SaveResult::saved &&
            app.settings().mode == MonitoringMode::recover, "ordinary account edits preserve previously enabled automatic login");
        app.shutdown();
    }
    {
        auto services = std::make_unique<Probe>("manual");
        auto* fake = services.get();
        fake->files[L"settings.json"] = R"({"formatVersion":1,"monitoringMode":"manual","extra":101,"tutorial":{"status":"skipped","extra":102}})";
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        check(!app.settings().background_checks && !app.next_check(), "a manual-mode legacy user remains on demand");
        app.set_draft("draft", "fixture-password");
        const auto draft = app.draft_revision();
        check(!app.set_auto_login(true) && !app.next_check(), "a modified draft cannot enable background login");
        app.discard_draft();
        check(draft > 0 && app.draft_revision() > draft, "discarding an edit invalidates an old credential confirmation");
        fake->fail_write = true;
        check(!app.set_auto_login(true) && app.settings().mode == MonitoringMode::manual && !app.next_check(),
            "failed preference writes cannot start remote work");
        fake->fail_write = false;
        check(app.set_auto_login(true) && app.set_auto_login(false) && !app.next_check() && app.settings().mode == MonitoringMode::manual,
            "the switch preserves the manual preference when turned off");
        check(app.set_auto_login(true), "saved credentials admit the automatic switch");
        app.pause();
        const auto before = app.next_check();
        check(app.set_background_checks(true) && app.settings().mode == MonitoringMode::recover &&
            app.next_check() == before && app.snapshot().paused, "editing the off-mode preference preserves an active schedule and user hold");
        check(app.set_auto_login(false) && app.settings().mode == MonitoringMode::observe &&
            app.set_auto_login(true) && app.snapshot().paused, "the background preference round-trips without clearing a pause");
        const auto encoded = json::parse(fake->files.at(L"settings.json"));
        check(encoded && encoded->bool_at("checkWhenOff") == true && encoded->number_at("extra") == 101 &&
            encoded->find("tutorial") && encoded->find("tutorial")->number_at("extra") == 102 && !fake->evidence().fake_auth_submissions,
            "unrelated version-one settings survive switch changes");
        app.shutdown();
    }
}

template<class Check> void check_radio(Check& check) {
    class SettingsRadio final : public wifiruntime::Fake {
    public:
        explicit SettingsRadio(wifi::Result first) : first_(first) {}
        wifi::Result recover_wifi(const std::vector<wifi::Network>& networks, bool power, const CancelToken& token) override {
            const auto result = Fake::recover_wifi(networks, power, token);
            return result == wifi::Result::notFound && evidence().fake_wifi_calls == 1 ? first_ : result;
        }
    private:
        const wifi::Result first_;
    };
    for (const auto first : {wifi::Result::wifiOff, wifi::Result::permissionRequired, wifi::Result::systemConnectionRequired}) {
        for (const bool automatic : {false, true}) {
            auto services = std::make_unique<SettingsRadio>(first);
            auto* fake = services.get();
            wifi::Preferences preferences;
            preferences.auto_join = automatic;
            fake->files[L"wifi-recovery.json"] = *preferences.encode();
            AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
            app.start();
            const auto due = app.next_check();
            const auto settings = fake->files.at(L"settings.json");
            const auto saved = fake->files.at(L"wifi-recovery.json");
            const auto& calls = fake->evidence().fake_wifi_calls;
            if (automatic) app.on_timer(kTimerWiFi);
            else check(app.search_wifi_once(), "an explicit search can encounter a Windows settings problem");
            wifiruntime::wait_for([&] { app.on_changed(); return calls == 1 && !app.worker_active(); });
            app.refresh_environment(); // Back from Windows settings, still without a physical attachment.
            app.on_timer(kTimerWiFi);
            const auto state = read(app, app.snapshot());
            const auto link = first == wifi::Result::permissionRequired ? "locationSettings" : "wirelessSettings";
            check(app.wifi_status() == wifi::status_key(first) && state.action == link && !state.offers("retryWiFi") &&
                  !app.can_retry_wifi_search() && calls == 1 && !app.worker_active(),
                  "returning from Windows settings preserves guidance without starting another search");
            if (automatic) {
                check(state.actions.size() == 1 && !state.offers("searchWiFi") && !app.search_wifi_once(),
                      "the automatic backoff cannot be bypassed by a one-time search");
            } else {
                check(state.actions.size() == 2 && state.offers("searchWiFi") &&
                      state.actions.back().action_label == "compact.state.wifiRetry" && app.search_wifi_once(),
                      "the user can explicitly search once more after correcting Windows settings");
                wifiruntime::wait_for([&] { app.on_changed(); return calls == 2 && !app.worker_active(); });
                app.on_timer(kTimerWiFi);
                check(calls == 2 && app.wifi_status() == "waiting" && !app.wifi_searching() && !fake->permitted_power,
                      "a manual retry performs just one more search without powering on Wi-Fi");
                fake->physical_path = true;
                app.refresh_environment();
                check(!read(app, app.snapshot()).offers("searchWiFi") && !app.search_wifi_once(),
                      "a new physical attachment also invalidates a manual retry");
            }
            check(calls == (automatic ? 1 : 2) && app.next_check() == due && app.wifi_preferences().auto_join == automatic &&
                  fake->files.at(L"settings.json") == settings && fake->files.at(L"wifi-recovery.json") == saved &&
                  !fake->evidence().fake_auth_submissions && !fake->evidence().network_calls && !fake->evidence().wifi_calls,
                  "Windows settings guidance and retry preserve monitoring, Wi-Fi preferences and isolation");
            app.shutdown();
        }
    }
    {
        class SameName final : public wifiruntime::Fake {
        public:
            win::NetworkSnapshot capture_network() override {
                auto result = wifiruntime::Fake::capture_network();
                result.current_label = NetworkLabel{"SZU-fixture", "wifi", "SZU-fixture", false};
                return result;
            }
        };
        auto services = std::make_unique<SameName>();
        auto* fake = services.get();
        fake->physical_path = true;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
        app.start();
        auto current = app.snapshot();
        current.status = EngineStatus::needsTrust;
        current.auto_login = AutoLoginState::needsTrust;
        current.can_trust = current.can_remember = current.has_saved = true;
        current.remembered = current.trusted = false;
        current.checked_at = AppController::wall_now();
        current.last_report = ConnectivityReport::simple(true, true);
        const auto asking = read(app, current);
        check(asking.asking && asking.headline == "compact.state.online" && asking.subtitle == L"SZU-fixture" &&
              asking.explanation == win::widen(copy::text("compact.state.sameName")) &&
              asking.offers("deny") && asking.offers("once") && asking.offers("allow") && !asking.offers("login"),
              "an unrelated attachment with the same SSID requires independent approval");
        const auto declined = compact_status(app, current, status::present(status::input_from(current)),
                                             AppController::wall_now(), current.epoch);
        check(!declined.asking && declined.actions.empty() && declined.headline == "compact.state.online" &&
            declined.subtitle == L"SZU-fixture" && declined.subtitle == declined.network && declined.detail.empty() &&
            declined.tray_state == "online" && declined.auto_checked &&
            !fake->evidence().fake_auth_submissions && !app.snapshot().trusted,
            "declining a namesake suppresses its question without granting trust or submitting any credentials");
        const auto previous = current.epoch++;
        check(compact_status(app, current, status::present(status::input_from(current)), AppController::wall_now(),
            previous).asking, "a decline from a different attachment cannot suppress approval");
        app.shutdown();
    }
    auto services = std::make_unique<Radio>();
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    const auto once = read(app, app.snapshot());
    check(!app.wifi_preferences().auto_join && app.can_search_wifi_once() && once.offers("searchWiFi") &&
          !once.offers("retryWiFi") && !fake->calls, "a manually requested search is independent of automatic searching");
    app.set_wifi_auto_join(true);
    const auto preference = fake->files.at(L"wifi-recovery.json");
    const auto due = app.next_check();
    const auto no_link = read(app, app.snapshot());
    check(no_link.line.position == motion::Position::disconnected && no_link.tray_state == "disconnected",
        "no attachment is distinct from an unknown campus failure");
    for (auto mode : {MonitoringMode::manual, MonitoringMode::observe, MonitoringMode::recover}) {
        auto blocked = app.snapshot();
        blocked.mode = mode;
        blocked.paused = mode == MonitoringMode::recover;
        blocked.recovery_write_failed = blocked.recovery_unreadable = true;
        const auto unavailable = read(app, blocked);
        check(unavailable.line.position == motion::Position::disconnected && unavailable.tray_state == "disconnected" &&
            unavailable.detail == "compact.state.journal" && unavailable.offers("guard") &&
            !unavailable.refresh_enabled && unavailable.actions.size() == 1,
            "an unplugged journal failure offers settings without probing, signing in or searching");
        blocked.recovery_unreadable = false;
        check(read(app, blocked).detail == "compact.state.writeFailed" && !read(app, blocked).offers("complete"),
            "an offline write error stays distinct from damaged data");
        blocked.read_only = true;
        check(!read(app, blocked).offers("guard"), "read-only sessions cannot offer journal repair");
    }
    app.on_timer(kTimerWiFi);
    wifiruntime::wait_for([&] { return fake->calls == 1; });
    const auto searching = read(app, app.snapshot());
    check(searching.offers("cancelWiFi") && app.cancel_wifi_search() && !app.cancel_wifi_search(),
        "search can be stopped exactly once while active");
    wifiruntime::wait_for([&] { app.on_changed(); return fake->late && app.can_retry_wifi_search(); });
    app.on_timer(kTimerWiFi);
    check(app.wifi_status() == "cancelled" && fake->calls == 1 && read(app, app.snapshot()).offers("retryWiFi") &&
        app.next_check() == due && app.wifi_preferences().auto_join && fake->files.at(L"wifi-recovery.json") == preference,
        "late success cannot override cancellation, start a new round or change saved choices");
    check(app.retry_wifi_search(), "an explicit retry may precede the automatic 30-second deadline");
    wifiruntime::wait_for([&] { app.on_changed(); return fake->calls == 2 && app.can_retry_wifi_search(); });
    check(app.wifi_status() == "busy" && read(app, app.snapshot()).detail == "wifiRecovery.status.busy",
        "Windows busy reaches the panel distinctly from a missing network");
    for (int round = 0; round < 2; ++round) {
        fake->physical_path = true;
        app.refresh_environment();
        app.on_timer(kTimerWiFi);
        check(!app.can_retry_wifi_search() && !app.retry_wifi_search() && fake->calls == 2 + round,
            "an existing attachment blocks both scheduled and immediate search");
        fake->physical_path = false;
        app.refresh_environment();
        app.on_timer(kTimerWiFi);
        wifiruntime::wait_for([&] { app.on_changed(); return fake->calls == 3 + round && app.can_retry_wifi_search(); });
        check(fake->calls == 3 + round && app.wifi_status() == (round == 0 ? "failed" : "waiting") &&
            !app.wifi_searching(), "a new disconnect can search again even after the previous worker threw");
    }
    app.pause();
    check(!app.retry_wifi_search() && app.wifi_status() == "paused" && !fake->evidence().network_calls &&
        !fake->evidence().fake_auth_submissions && !fake->evidence().vault_accesses,
        "a paused selection cannot be bypassed through retry, real networking or the vault");
    app.shutdown();
}

class CyclingRadio final : public wifiruntime::Fake {
public:
    enum class Link { campus, hotspot, cable, unknown, none };
    Link link = Link::campus;
    std::atomic<int> calls{0}, released{0}, active{0}, peak{0}, joined{0}, cancelled{0};
    std::atomic<bool> targets_valid{true}, stalled{false};

    win::NetworkSnapshot capture_network() override {
        win::NetworkSnapshot result;
        result.path.link_active = link == Link::campus || link == Link::hotspot;
        result.other_physical_link_active = link == Link::cable;
        result.path.usable = result.path.link_active || result.other_physical_link_active;
        result.path.identity = "offline-" + std::to_string(static_cast<int>(link));
        result.access = result.path.link_active ? "wifi" : result.other_physical_link_active ? "ethernet" :
            link == Link::unknown ? "unknown" : "none";
        return result;
    }
    wifi::Result recover_wifi(const std::vector<wifi::Network>& networks, bool power, const CancelToken& token) override {
        if (power || networks.size() != 1 || networks.front().id != id || networks.front().ssid != "SZU-fixture" ||
            !networks.front().valid_until) targets_valid = false;
        const int workers = ++active;
        peak = std::max(peak.load(), workers);
        const int request = ++calls;
        // Simulate an OS callback that succeeds even after the caller withdrew its request.
        wifiruntime::wait_for([&] { return released >= request; });
        if (released < request) stalled = true;
        if (token.cancelled()) ++cancelled;
        else ++joined;
        --active;
        return wifi::Result::joined;
    }
};

template<class Check> void check_repeated_disconnects(Check& check) {
    const auto instance = GetModuleHandleW(nullptr);
    const auto parent = CreateWindowExW(0, L"STATIC", L"Offline background fixture", WS_POPUP, 0, 0, 1, 1,
                                        nullptr, nullptr, instance, nullptr);
    const auto window = parent ? CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 1, 1, parent, nullptr, instance, nullptr) : nullptr;
    check(parent && window, "a native child pane can be toggled inside a hidden test host");
    if (!window) { if (parent) DestroyWindow(parent); return; }
    auto services = std::make_unique<CyclingRadio>();
    auto* fake = services.get();
    AppController app(window, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    app.set_wifi_auto_join(true);
    const auto preferences = fake->files.at(L"wifi-recovery.json");
    const auto settings = fake->files.at(L"settings.json");
    int notices = 0, completed = 0, shown = 0, suppressed = 0, unknown = 0, joining = 0;
    const auto drain = [&] {
        MSG message{};
        while (PeekMessageW(&message, window, kMsgChanged, kMsgChanged, PM_REMOVE)) app.on_changed();
        while (PeekMessageW(&message, window, kMsgNetwork, kMsgNetwork, PM_REMOVE)) ++notices;
    };
    const auto select_link = [&](CyclingRadio::Link link) {
        fake->link = link;
        app.refresh_environment();
        drain();
    };
    const auto await_request = [&](int request) {
        wifiruntime::wait_for([&] {
            drain();
            if (fake->calls < request) app.on_timer(kTimerWiFi);
            return fake->calls == request && app.wifi_searching();
        });
        return fake->calls == request && app.wifi_searching();
    };
    for (int cycle = 0; cycle < 100; ++cycle) {
        const int previous = fake->calls;
        for (const auto link : {CyclingRadio::Link::campus, CyclingRadio::Link::hotspot,
                                CyclingRadio::Link::cable, CyclingRadio::Link::unknown}) {
            select_link(link);
            app.on_timer(kTimerWiFi);
            if (app.wifi_status() == "connected" && !app.retry_wifi_search() && fake->calls == previous) ++suppressed;
            if (link == CyclingRadio::Link::unknown) {
                const auto observation = read(app, app.snapshot());
                if (observation.headline == "compact.state.unknown" && observation.line.position == motion::Position::network &&
                    observation.tray_state == "idle" && !observation.offers("retryWiFi") &&
                    observation.detail != "wifiRecovery.status.connected") ++unknown;
            }
        }
        select_link(CyclingRadio::Link::none);
        int request = previous + 1;
        if (!await_request(request)) break;
        ShowWindow(window, SW_SHOWNA);
        const bool open = GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE;
        app.on_timer(kTimerWiFi);
        ShowWindow(window, SW_HIDE);
        if (open && !(GetWindowLongPtrW(window, GWL_STYLE) & WS_VISIBLE) && !IsWindowVisible(parent) &&
            app.wifi_searching() && fake->calls == request) ++shown;
        if (cycle % 10 == 0) {
            const auto deadline = app.next_check();
            if (!app.cancel_wifi_search() || app.retry_wifi_search()) break;
            app.on_timer(kTimerWiFi);
            fake->released = request;
            wifiruntime::wait_for([&] { drain(); return app.can_retry_wifi_search(); });
            app.on_timer(kTimerWiFi);
            drain();
            if (notices != completed || app.wifi_status() != "cancelled" || app.next_check() != deadline ||
                fake->calls != request || !app.retry_wifi_search() || !await_request(++request)) break;
        }
        fake->released = request;
        wifiruntime::wait_for([&] { drain(); return notices > completed && app.wifi_status() == "joined"; });
        if (notices != completed + 1 || app.wifi_status() != "joined" || fake->stalled) break;
        const auto settling = read(app, app.snapshot());
        if (settling.headline == "compact.state.locating" && settling.line.position == motion::Position::network &&
            !settling.offers("retryWiFi") && settling.network != win::widen(copy::text("env.access.none"))) ++joining;
        select_link(CyclingRadio::Link::campus);
        if (app.wifi_status() != "connected") break;
        ++completed;
    }
    fake->released = 1000;
    app.shutdown();
    std::printf("Offline Wi-Fi cycles %d, joins %d, searches %d, cancelled %d, notifications %d, peak %d, blocked %d, pane toggles %d\n",
                completed, fake->joined.load(), fake->calls.load(), fake->cancelled.load(), notices, fake->peak.load(), suppressed, shown);
    check(completed == 100 && fake->calls == 110 && fake->joined == 100 && fake->cancelled == 10 && notices == 100 &&
          fake->peak == 1 && !fake->active && !fake->stalled && fake->targets_valid,
          "100 disconnects complete without overlap or notifications from ten late, cancelled joins");
    check(shown == 100 && suppressed == 400, "pane toggles preserve work and active links suppress every search");
    check(unknown == 100 && joining == 100,
        "unknown links and just-completed joins never display a contradictory disconnected state or invite a retry");
    check(fake->files.at(L"wifi-recovery.json") == preferences && fake->files.at(L"settings.json") == settings &&
          !fake->evidence().network_calls && !fake->evidence().fake_auth_submissions && !fake->evidence().wifi_calls &&
          !fake->evidence().vault_accesses && !fake->evidence().production_storage_accesses && !fake->evidence().watchers_started,
          "repeated recovery preserves preferences and stays entirely inside the injected runtime");
    DestroyWindow(parent);
}
}  // namespace compactfixture

template<class Check> void run_compact_status_runtime_tests(Check& check) {
    compactfixture::check_timing(check);
    compactfixture::check_timer_handoff(check);
    compactfixture::check_settings(check);
    compactfixture::check_actions(check);
    compactfixture::check_radio(check);
    compactfixture::check_repeated_disconnects(check);
}
