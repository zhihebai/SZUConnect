#pragma once
#include "wifi_runtime_tests.hpp"
#include <condition_variable>
#include <mutex>

namespace shutdownruntime {
class LateCapture final : public wifiruntime::Fake {
public:
    LateCapture() { physical_path = true; }

    szu::win::NetworkSnapshot capture_network() override {
        auto path = wifiruntime::Fake::capture_network();
        if (++captures == 1) return path;
        std::unique_lock lock(mutex);
        entered = true;
        gate.notify_all();
        if (!gate.wait_for(lock, std::chrono::seconds(5), [&] { return released; })) timed_out = true;
        path.path.identity = "late-fixture";
        return path;
    }
    bool await_capture() {
        std::unique_lock lock(mutex);
        return gate.wait_for(lock, std::chrono::seconds(3), [&] { return entered; });
    }
    void stop_watchers() override {
        std::lock_guard lock(mutex);
        released = true;
        gate.notify_all();
    }
    szu::ConnectivityReport probe(szu::ProbeMode, const szu::CancelToken&) override {
        ++probes;
        return szu::ConnectivityReport::simple(false, false);
    }
    std::optional<szu::ConnectivityReport> system_connectivity(szu::ProbeMode, const szu::CancelToken&) override {
        ++system_probes;
        return std::nullopt;
    }
    std::atomic<int> captures{0}, probes{0}, system_probes{0};
    bool timed_out = false;

private:
    std::mutex mutex;
    std::condition_variable gate;
    bool entered = false, released = false;
};
}

template<class Check> void run_shutdown_runtime_tests(Check& check) {
    using namespace szu::app;
    auto services = std::make_unique<shutdownruntime::LateCapture>();
    auto* fake = services.get();
    AppController app(nullptr, RuntimeMode::normal, std::move(services), [](UINT) { return true; });
    app.start();
    const auto memory = fake->files[L"network-memory.json"];
    check(!app.worker_active(), "idle controller permits maintenance");
    app.on_timer(kTimerAuto);
    check(fake->await_capture() && app.worker_active() && !app.snapshot().busy,
          "maintenance sees pending automatic capture before core admission");
    app.shutdown();
    check(!fake->timed_out && fake->captures == 2 && !app.worker_active() && app.snapshot().sleeping,
          "shutdown joins late capture with admission closed");
    app.on_resume();
    app.on_timer(kTimerAuto);
    app.shutdown();
    check(app.snapshot().sleeping && !app.snapshot().network_available && !app.next_check() &&
          fake->captures == 2 && !fake->probes && !fake->system_probes &&
          !fake->evidence().fake_auth_submissions && !fake->evidence().network_calls &&
          fake->files[L"network-memory.json"] == memory,
          "late capture and wake cannot probe, authenticate or change memory after shutdown");
}
