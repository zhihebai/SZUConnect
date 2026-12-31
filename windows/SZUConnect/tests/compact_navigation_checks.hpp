#pragma once

#include "../app/views.hpp"
#include "manual_priority_runtime_tests.hpp"
#include <utility>

namespace szu::app {

// Drive the real window procedure while a separately owned fake controller
// holds each operation at its boundary. Its timers and notices go to the sink.
template<class Rebuild, class Expect>
bool check_compact_navigation(HWND host, HWND sink, std::shared_ptr<AppController>& app,
                              std::unique_ptr<ViewContext>& ctx, UiState& ui, Rebuild rebuild, Expect expect) {
    using priorityruntime::Phase;
    if (!app || !app->offline_smoke() || !ctx || &ctx->app != app.get() || !IsWindowVisible(host)) return false;
    auto original_app = std::move(app);
    auto original_ctx = std::move(ctx);
    auto original_ui = std::exchange(ui, UiState{});
    const auto key = [host](WPARAM code) { SendMessageW(host, WM_KEYDOWN, code, 0); };
    const auto run = [&](Phase phase, bool manual = false) {
        auto services = std::make_unique<priorityruntime::Fake>(phase);
        auto* fake = services.get();
        ui = UiState{};
        app = std::make_shared<AppController>(sink, RuntimeMode::offlineSmoke, std::move(services));
        ctx.reset(new ViewContext{*app, ui, host, original_ctx->refresh, original_ctx->open,
                                  original_ctx->close, original_ctx->copied});
        app->start();
        rebuild();
        const bool authentication = phase == Phase::discovering || phase == Phase::loggingIn;
        const auto result = [&] {
            if (manual) key(VK_F5);
            else app->on_timer(kTimerAuto);
            if (authentication) {
                wifiruntime::wait_for([&] { return !app->worker_active(); });
                app->on_changed();
                app->on_timer(kTimerAuto);
            }
            wifiruntime::wait_for([&] { return fake->gate_entries > 0; });
            app->on_changed();
            rebuild();
            const auto state = app->snapshot();
            if (!expect(fake->gate_entries == 1 && state.busy &&
                        state.busy_kind == (manual ? OperationKind::manual : OperationKind::automatic),
                        "keyOperationGated")) return false;
            if (!manual && !authentication) {
                key(VK_F5);
                wifiruntime::wait_for([&] { return !app->worker_active(); });
                app->on_changed();
                return expect(fake->cancelled && fake->probe_calls == 2 && !fake->discovery_calls &&
                              !fake->attempt_calls && !app->snapshot().busy && app->next_check(),
                              phase == Phase::website ? "keyTakesOverWebsite" : "keyTakesOverProbe");
            }
            const auto check = app->active_check();
            const auto unchanged = [&] {
                return IsWindowVisible(host) && !fake->gate_ended && app->active_check() == check &&
                    app->snapshot().status == state.status && app->snapshot().busy;
            };
            ui.advanced_network = true;
            rebuild();
            key(VK_ESCAPE);
            if (!expect(!ui.advanced_network && unchanged(), "keyCloseDetailsKeepsOperation")) return false;
            if (authentication) {
                key(VK_F5);
                return expect(!check && unchanged() && fake->probe_calls == 2 &&
                              state.status == (phase == Phase::discovering ? EngineStatus::discovering : EngineStatus::loggingIn),
                              "keyProtectsAuthentication");
            }
            ui.page = Page::records;
            ui.history_searching = true;
            ui.search = L"offline";
            rebuild();
            key(VK_ESCAPE);
            if (!expect(check && !ui.history_searching && ui.search.empty() && ui.page == Page::records &&
                        unchanged(), "keyCloseSearchKeepsCheck")) return false;
            key(VK_ESCAPE);
            if (!expect(ui.page == Page::connection && unchanged(), "keyCloseHistoryKeepsCheck")) return false;
            key(VK_ESCAPE);
            wifiruntime::wait_for([&] { return !app->worker_active(); });
            return expect(IsWindowVisible(host) && !app->active_check() && fake->cancelled && fake->probe_calls == 1,
                          "keyHomeCancelsForegroundCheck");
        }();
        app->shutdown();
        const auto& evidence = app->runtime_evidence();
        return result && expect(!evidence.formal_services_created && !evidence.production_storage_accesses &&
                                !evidence.vault_accesses && !evidence.network_calls && !evidence.wifi_calls &&
                                !evidence.fake_auth_submissions, "keyOperationsIsolated");
    };
    const bool passed = run(Phase::checking, true) && run(Phase::checking) && run(Phase::website) &&
                        run(Phase::discovering) && run(Phase::loggingIn);
    ctx = std::move(original_ctx);
    app = std::move(original_app);
    ui = std::move(original_ui);
    rebuild();
    return passed;
}

}  // namespace szu::app
