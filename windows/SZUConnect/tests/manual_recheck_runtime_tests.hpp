#pragma once
#include "auto_timer_recovery_runtime_tests.hpp"
#include <stdexcept>

namespace manualrecheckruntime {
using namespace szu;
using namespace szu::app;
using Arm = autotimerruntime::Arm;

// Drain the serial worker before dispatching its coalesced UI notification.
// A failed timer allocation and manual mode intentionally have no next_check().
inline void drain(AppController& app) {
    wifiruntime::wait_for([&] { return !app.worker_active(); });
    app.on_changed();
}

enum class Response { healthy, unexpected, timeout, portal };

class Fake final : public campusverificationruntime::Fake {
public:
    Fake() : campusverificationruntime::Fake("recover") {}
    win::CredentialVault::ReadStatus read_credentials(Credentials& credentials) override {
        credentials = {"fixture-user", "fixture-password"};
        return win::CredentialVault::ReadStatus::found;
    }
    ConnectivityReport probe(ProbeMode mode, const CancelToken& token) override {
        const auto signal = response.load();
        if (signal == Response::healthy) return campusverificationruntime::Fake::probe(mode, token);
        ++probes;
        if (block_probe) wifiruntime::wait_for([&] { return release_probe.load(); });
        auto failure = ConnectivityReport::simple(signal == Response::portal, false);
        if (signal == Response::portal) {
            failure.microsoft.state = EndpointState::redirect;
            failure.microsoft.campus_area_hint = CampusPortalHint::teaching;
            failure.microsoft.authentication_required = true;
        } else if (signal == Response::timeout) {
            failure.apple.state = failure.microsoft.state = EndpointState::timeout;
        } else {
            failure.apple.state = EndpointState::dns;
            failure.microsoft.state = EndpointState::unexpectedResponse;
        }
        failure.mode = mode;
        return failure; // Deliberately return the failure even after cancellation.
    }
    CampusDiscovery discover(CampusArea area, const CancelToken& token) override {
        if (throw_discovery.exchange(false)) throw std::runtime_error("fixture discovery failed");
        return campusverificationruntime::Fake::discover(area, token);
    }
    LoginAttempt attempt(const Credentials& credentials, CampusArea, const CancelToken&) override {
        ++evidence().fake_auth_submissions;
        fake_credentials = credentials.account == "fixture-user" && credentials.password == "fixture-password";
        response = Response::healthy;
        LoginAttempt result; result.outcome = Outcome::success;
        return result;
    }
    std::atomic<Response> response{Response::healthy};
    std::atomic<bool> block_probe{false}, release_probe{false}, throw_discovery{false}, fake_credentials{false};
};
}

template<class Check> void run_manual_recheck_runtime_tests(Check& check) {
    using namespace manualrecheckruntime;
    for (const bool complete : {false, true}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        Arm arm;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [&](UINT wait) { return arm(wait); });
        app.start();
        app.on_timer(kTimerAuto); drain(app);
        const auto scheduled = app.next_check();
        const auto armed = arm.waits.size();
        check(scheduled && *scheduled > AppController::wall_now() + 10 && app.snapshot().online &&
              app.snapshot().remembered && app.check(), "a healthy remembered attachment admits a read-only check");
        drain(app);
        check(app.next_check() == scheduled && arm.waits.size() == armed && fake->probes == 2,
              "a successful manual check neither postpones nor accelerates regular monitoring");
        const auto epoch = app.snapshot().epoch;
        const int discoveries = fake->discoveries;
        fake->response = Response::unexpected;
        check(complete ? app.check_complete() : app.check(), "accept a manual probe on the same live attachment");
        drain(app);
        const auto earlier = app.next_check();
        const auto result = app.snapshot();
        check(earlier && earlier < scheduled && arm.waits.size() == armed + 1 && arm.waits.back() > 0 &&
              arm.waits.back() <= 1000 && result.status == EngineStatus::offline && result.epoch == epoch &&
              result.last_report && result.last_report->mode == (complete ? ProbeMode::complete : ProbeMode::quick) &&
              app.settings().probe == ProbeMode::quick && fake->probes == 3 && fake->discoveries == discoveries &&
              !fake->evidence().fake_auth_submissions,
              "a failed manual probe requests a one-second automatic recheck without switching scope or logging in");
        app.on_changed(); app.on_changed();
        check(app.check(), "a second explicit probe may arrive before automatic confirmation");
        drain(app);
        check(app.next_check() == earlier && arm.waits.size() == armed + 1 && fake->probes == 4,
              "repeated failures and UI notifications keep the original earlier deadline");
        app.on_timer(kTimerAuto); drain(app);
        check(app.snapshot().status == EngineStatus::confirming && fake->probes == 5 &&
              fake->discoveries == discoveries && !fake->evidence().fake_auth_submissions,
              "two manual failures never replace either of the two automatic observations");
        app.on_timer(kTimerAuto); drain(app);
        check(app.snapshot().online && app.snapshot().epoch == epoch && fake->fake_credentials &&
              fake->evidence().fake_auth_submissions == 1 && app.next_check() &&
              !fake->evidence().network_calls && !fake->evidence().vault_accesses && !fake->evidence().fake_wifi_calls,
              "only the second automatic failure may reach fresh discovery and one isolated submission");
        app.shutdown();
    }
    for (const std::string reason : {"pause", "observe", "manual", "cooldown", "unknown", "metered", "backoff", "timeout"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        fake->constrained = reason == "metered";
        if (reason == "unknown") fake->files.erase(L"network-memory.json");
        if (reason == "cooldown") fake->files[L"recovery.json"] =
            "{\"schema\":1,\"generation\":1,\"holds\":[],\"notBefore\":" +
            std::to_string(static_cast<long long>(AppController::wall_now() + 90)) + "}";
        Arm arm;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [&](UINT wait) { return arm(wait); });
        app.start();
        if (reason == "observe") app.set_mode(MonitoringMode::observe);
        if (reason == "manual") app.set_mode(MonitoringMode::manual);
        if (reason == "pause") app.pause();
        if (reason != "manual") { app.on_timer(kTimerAuto); drain(app); }
        fake->response = reason == "timeout" ? Response::timeout : Response::unexpected;
        if (reason == "backoff") {
            app.on_timer(kTimerAuto); drain(app);
            fake->throw_discovery = true;
            app.on_timer(kTimerAuto); drain(app);
            check(app.next_check() && *app.next_check() > AppController::wall_now() + 30,
                  "an automatic discovery error starts a protected retry delay");
        }
        const auto before = app.next_check();
        const auto arms = arm.waits.size();
        check(app.check(), "a protected session can still run a read-only physical check");
        drain(app);
        check(app.next_check() == before && arm.waits.size() == arms && !fake->evidence().fake_auth_submissions &&
              (reason != "cooldown" || app.snapshot().cooldown_remaining) &&
              (reason != "pause" || app.snapshot().paused),
              "manual failure preserves non-recovery modes, protection, ordinary timeout cadence and retry backoff");
        app.shutdown();
    }
    {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        Arm arm;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [&](UINT wait) { return arm(wait); });
        app.start(); app.on_timer(kTimerAuto); drain(app);
        const auto before = app.next_check();
        const auto arms = arm.waits.size();
        fake->response = Response::unexpected;
        check(app.check(), "accept the failed probe before the next coalesced change notification");
        wifiruntime::wait_for([&] { return !app.worker_active(); });
        fake->response = Response::healthy;
        check(app.check(), "a new read-only probe may complete before the previous UI notification");
        drain(app);
        check(app.snapshot().online && app.next_check() == before && arm.waits.size() == arms && fake->probes == 3,
              "a superseded failure cannot accelerate a newer successful report");
        app.shutdown();
    }
    {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        Arm arm;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [&](UINT wait) { return arm(wait); });
        app.start(); app.on_timer(kTimerAuto); drain(app);
        fake->response = Response::portal; arm.fail = true;
        check(app.check_complete(), "a manual check sees a portal on one endpoint despite success on the other");
        drain(app);
        const auto attempts = arm.waits.size();
        check(!app.next_check() && attempts && arm.waits.back() <= 1000, "a failed allocation retains the short deadline privately");
        arm.fail = false;
        app.on_changed(); app.on_timer(kTimerAuto); app.on_changed();
        check(arm.waits.size() == attempts && !app.next_check() && fake->probes == 2,
              "the consumed recheck cannot spin timer allocation or accept a stale timer callback");
        app.on_timer(kTimerWiFi);
        check(arm.waits.size() == attempts + 1 && app.next_check() && arm.waits.back() <= 1000 &&
              fake->probes == 2 && !fake->evidence().fake_auth_submissions,
              "maintenance re-arms the original short deadline without doing network work");
        app.shutdown();
    }
    for (const std::string boundary : {"cancel", "sleep", "change", "due"}) {
        auto services = std::make_unique<Fake>(); auto* fake = services.get();
        Arm arm;
        AppController app(nullptr, RuntimeMode::normal, std::move(services), [&](UINT wait) { return arm(wait); });
        app.start(); app.on_timer(kTimerAuto); drain(app);
        const auto scheduled = app.next_check();
        const auto epoch = app.snapshot().epoch;
        fake->response = Response::unexpected;
        fake->block_probe = true;
        check(app.check(), "accept a blocked read-only check");
        wifiruntime::wait_for([&] { return fake->probes == 2; });
        app.on_changed();
        check(app.worker_active() && app.next_check() == scheduled, "an in-flight probe is not a failure signal");
        if (boundary == "cancel") check(app.cancel_check(app.active_check()), "cancel a live manual check");
        if (boundary == "sleep") app.on_suspend();
        if (boundary == "change") { fake->changed = true; app.on_network_signal(); app.on_timer(kTimerNetwork); }
        const auto expected = app.next_check();
        if (boundary == "due") app.on_timer(kTimerAuto);
        fake->release_probe = true; drain(app); app.on_changed();
        check(app.next_check() == expected && (boundary != "sleep" || !expected) &&
              (boundary != "change" || app.snapshot().epoch != epoch) &&
              !app.worker_active() && !fake->evidence().fake_auth_submissions,
              "late completion respects cancellation, sleep, physical replacement and a deferred due timer");
        app.shutdown();
    }
}
