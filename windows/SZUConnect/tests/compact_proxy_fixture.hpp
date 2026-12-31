#pragma once

namespace szu::app {
struct OfflineProxyGallery {
    static void environment(AppController& app, bool proxy, bool tunnel) {
        app.proxy_.state = proxy ? "on" : "off";
        app.network_.tunnel_known = true;
        app.network_.tunnel = {tunnel, tunnel ? 1 : 0};
        app.network_.path.tunnel = false;
    }

    static void preview(AppController& app) {
        auto& state = app.proxy_config_preview_;
        state.format = app.proxy_config_format();
        state.ready = state.changed = true;
        state.filename = "example.yaml";
        state.changes = {"rules", "dns", "tun"};
        app.proxy_config_has_backup_ = true;
    }

    static void result(AppController& app, bool timeout) {
        auto& state = app.compat_;
        state.done = state.current_path_included = true;
        state.input.campus_direct = state.input.public_direct = state.input.public_system = "reachable";
        state.input.campus_system = timeout ? "timeout" : "reachable";
        state.verdict = compat::diagnose(state.input);
    }
};
}
