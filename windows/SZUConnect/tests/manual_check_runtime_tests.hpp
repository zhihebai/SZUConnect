#pragma once

#include "design_parity_runtime_tests.hpp"
#include "wifi_runtime_tests.hpp"

#include <atomic>
#include <memory>
#include <optional>
#include <utility>

namespace manualcheckruntime {

class Queued final : public wifiruntime::Fake {
public:
    std::atomic<int> system_calls{0};

    std::optional<szu::ConnectivityReport> system_connectivity(szu::ProbeMode scope, const szu::CancelToken&) override {
        ++system_calls;
        auto report = szu::ConnectivityReport::simple(true, true);
        report.mode = scope;
        return report;
    }
};

}

template<class Check> void run_manual_check_runtime_tests(Check& check) {
    using namespace szu;
    using namespace szu::app;
    for (const bool complete : {false, true}) {
        auto services = std::make_unique<manualcheckruntime::Queued>();
        auto* fake = services.get();
        fake->block = true;
        fake->virtual_path = true;
        AppController app(nullptr, RuntimeMode::normal, std::move(services));
        app.start();
        app.set_wifi_auto_join(true);
        app.on_timer(kTimerWiFi);
        wifiruntime::wait_for([&] { return fake->evidence().fake_wifi_calls == 1; });
        const bool accepted = complete ? app.check_complete() : app.check();
        const auto id = app.active_check();
        check(accepted && id && app.snapshot().busy && app.snapshot().busy_kind == OperationKind::manual &&
              !app.check() && !app.check_complete() && app.active_check() == id,
              "a queued read-only check has a stable cancellable identity before worker admission");
        if (complete) app.set_mode(MonitoringMode::observe);
        else check(app.cancel_check(id), "immediate cancellation accepts the pending check");
        check(!app.active_check() && !app.cancel_check(id) && (complete || !fake->wifi_cancelled),
              "a revoked check cannot be cancelled twice, and explicit check cancellation leaves the radio alone");
        fake->release_wifi = true;
        bool started = false;
        wifiruntime::wait_for([&] { started = app.check(); return started; });
        wifiruntime::wait_for([&] { return !app.active_check() && fake->system_calls > 0; });
        check(started && !app.cancel_check(id) && fake->evidence().fake_probe_calls == 1 &&
              fake->system_calls == 1 && app.system_checked_mode() == ProbeMode::quick &&
              fake->wifi_cancelled == complete && !fake->evidence().fake_auth_submissions,
              "only the replacement runs and only leaving recovery stops the radio");
        app.shutdown();
    }
    {
        auto services = std::make_unique<designparityruntime::SystemGate>();
        auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services));
        app.start();
        app.check_complete();
        wifiruntime::wait_for([&] { return fake->system_calls == 1 && !app.snapshot().busy; });
        const auto previous = app.active_check();
        app.set_mode(MonitoringMode::observe);
        check(previous && !app.active_check() && !app.system_connectivity_running() &&
              app.snapshot().last_report && app.snapshot().last_report->mode == ProbeMode::complete,
              "a mode change revokes the pending system probe while preserving completed physical evidence");
        wifiruntime::wait_for([&] { return app.check(); });
        const auto replacement = app.active_check();
        fake->release(1);
        wifiruntime::wait_for([&] { return fake->system_calls == 2; });
        check(replacement && replacement != previous && !app.cancel_check(previous) &&
              app.active_check() == replacement && fake->cancelled == 1 && !app.system_connectivity(),
              "a late system response and old cancel action cannot affect a new request");
        fake->release(20);
        wifiruntime::wait_for([&] { return !app.active_check() && app.system_checked_at(); });
        check(app.system_checked_mode() == ProbeMode::quick && fake->probes == 2 &&
              !fake->evidence().network_calls && !fake->evidence().fake_auth_submissions,
              "the second request publishes its own scope and never authenticates");
        app.shutdown();
    }
}
