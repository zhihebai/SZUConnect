#include <atomic>
#include <chrono>
#include <cstdlib>
#include <future>
#include <iostream>
#include <string>

#include "szu/win/system.hpp"

namespace {
using namespace std::chrono_literals;
using szu::win::SingleInstance;

void check(bool passed, const char* label) {
    if (passed) return;
    std::cerr << "FAILED: " << label << '\n';
    std::exit(1);
}

void startup(const std::wstring& key) {
    SingleInstance missing(key.c_str(), true);
    check(!missing.valid(), "activation-only launch cannot claim a missing instance");
    SingleInstance primary(key.c_str());
    SingleInstance other((key + L".Other").c_str());
    check(primary.valid() && primary.primary() && other.primary(), "independent launch modes");
    std::atomic<unsigned> activations = 0;
    const auto activate = [&] { ++activations; return true; };
    check(!primary.forward_activation(false, activate, 0), "primary never forwards to itself");
    std::promise<void> waiting;
    auto started = waiting.get_future();
    auto pending = std::async(std::launch::async, [&] {
        SingleInstance secondary(key.c_str());
        check(secondary.valid() && !secondary.primary() && !secondary.window_ready(), "secondary cannot publish readiness");
        check(secondary.forward_activation(true, activate, 0), "background duplicate returns without waiting");
        check(!secondary.forward_activation(false, activate, 0), "no activation before the owner is ready");
        waiting.set_value();
        return secondary.forward_activation(false, activate, 3000);
    });
    check(started.wait_for(3s) == std::future_status::ready, "secondary started");
    check(pending.wait_for(30ms) == std::future_status::timeout && !activations, "activation waits without an early callback");
    check(primary.window_ready() && !primary.window_ready(), "publish readiness once");
    check(pending.get() && activations == 1, "queued foreground launch activates once");
    SingleInstance later(key.c_str(), true);
    check(later.valid() && !later.primary(), "ready window retains the instance");
    check(later.forward_activation(true, activate, 0) && activations == 1, "ready background launch stays silent");
    check(!later.forward_activation(false, [] { return false; }, 0), "failed activation is reported");
    check(later.forward_activation(false, activate, 0) && activations == 2, "next launch still works");
}
}  // namespace

int main() {
    const auto key = L"Local\\SZUConnect.Test.SingleInstance." + std::to_wstring(GetCurrentProcessId());
    startup(key);
    SingleInstance restart(key.c_str());
    check(restart.primary() && restart.window_ready(), "shutdown releases the instance");
    std::cout << "Isolated single-instance launch checks passed.\n";
}
