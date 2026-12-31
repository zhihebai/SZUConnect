#include "main_window.hpp"

#include <algorithm>
#include <cmath>
#include <commctrl.h>
#include <shellapi.h>
#include <utility>
#include <windowsx.h>

#include "../resources/resource.h"
#include "compact_history.hpp"
#include "compact_home.hpp"
#include "compact_motion.hpp"
#include "compact_settings.hpp"
#include "taskbar_settings.hpp"
#include "shared_copy.hpp"

namespace szu::app {
namespace {
constexpr UINT_PTR kCheckUpdates = 14;
constexpr UINT_PTR kNoticeRetry = 0x5318;
constexpr UINT kRefreshWindows = WM_APP + 25;
constexpr UINT kCloseTool = WM_APP + 26;

CompactStatus read_state(const AppController& app, const UiState& ui, const EngineSnapshot& snap) {
    return compact_status(app, snap, status::present(status::input_from(snap)),
                          AppController::wall_now(), ui.declined_prompt(snap, app));
}

std::wstring utility_title(const std::string& name) {
    if (name == "proxyAssistant") return T("proxyAssistant.title");
    return T(name == "help" ? "help.title" : name == "about" ? "about.title" : "nav.settings");
}
}

bool MainWindow::create_tool() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &MainWindow::window_proc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = offline_smoke_ ? L"SZUConnect.OfflineSmoke.Utility.v1" :
        read_only_ ? L"SZUConnect.Observe.Utility.v1" : L"SZUConnect.Utility.v1";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    auto title = utility_title(ui_.tool);
    if (ui_.tool != "about") title += L" - " + T("app.name");
    if (read_only_) title += L"（" + T("settings.readOnlyMode") + L"）";
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, title.c_str(),
        CompactWindow::host_style & ~(WS_THICKFRAME | WS_MAXIMIZEBOX), 0, 0, CompactWindow::utility_width,
        CompactWindow::utility_height, nullptr, nullptr, instance_, this);
    return hwnd_ != nullptr;
}

MainWindow* MainWindow::ensure_tool(const std::string& name) {
    auto& window = tools_[name];
    if (!window || !IsWindow(window->hwnd_)) {
        window = std::make_unique<MainWindow>(instance_, read_only_, false, offline_smoke_);
        window->owner_ = this;
        window->ui_.tool = name;
        window->ui_.page = name == "settings" ? Page::settings : Page::connection;
        if (!window->create_tool()) {
            window.reset();
            if (!offline_smoke_) MessageBoxW(hwnd_, T("compact.tools.openFailed").c_str(), T("app.name").c_str(), MB_ICONERROR);
            return nullptr;
        }
    }
    return window.get();
}

void MainWindow::open_tool(const std::string& name, const std::string& destination, MainWindow* caller) {
    if (owner_) return owner_->open_tool(name, destination, this);
    if (quitting_ || exit_prompt_ || !IsWindowEnabled(hwnd_) || !app_) return;
    if (name == "settings" && ui_.tutorial_visible) {
        if (!ui_.overlays.empty()) { show_and_focus(); return; }
        if (destination == "settings" || destination == "account" || destination == "wifi" ||
            destination == "website" || destination == "guard" || destination == "memory") {
            const auto step = destination == "wifi" ? "wifi" : destination == "website" ? "websites" :
                (destination == "memory" || destination == "guard") ? "memory" : "account";
            return show_tutorial_step(guide_step(step));
        }
        close_overlay();
    }
    auto* window = ensure_tool(name);
    if (!window) return;
    auto& source = caller ? *caller : *this;
    if (&source != window) {
        window->tool_return_ = source.host_interactive() ?
            ToolReturn{source.hwnd_, source.presentation_, source.activation_id_.empty() ?
                       source.interaction_.focused : source.activation_id_} : ToolReturn{};
    }
    window->keyboard_cues_ = source.keyboard_cues_;
    auto& ui = window->ui_;
    if (name == "proxyAssistant" && (window->hiding_ || !IsWindowVisible(window->hwnd_))) {
        app_->set_proxy_config_format(proxyassist::Format::clashVergeScript);
        app_->open_proxy_assistant();
        ui.proxy_assistant_client = 0;
        ui.proxy_client_picker = false;
        ui.proxy_file_choices_expanded = ui.proxy_advanced_expanded = ui.proxy_verge_tun_expanded = false;
        ui.home_focus = "page.start";
    }
    if (name == "settings" && (ui.overlays.empty() || ui.network_edit_pending())) {
        ui_.home_form_suspended = true;
        ui_.auto_login_prompt = ui_.show_password = false;
        if (ui.overlays.empty() && destination != name) {
            if ((destination == "website" || destination == "updates") && window->confirm_settings_change(destination)) {
                window->show_and_focus();
                return;
            }
            ui.settings_tab = destination == "website" ? 1 : destination == "updates" ? 2 : 0;
            if (destination == "updates") ui.home_focus = "settings.updates";
            if (destination == "account") {
                ui.settings_edit_account = true;
                ui.home_focus = "account.account";
            }
            if (destination == "website") ui.home_focus = "home.websites";
            if (destination == "guard" || destination == "memory") {
                ui.settings_guard_expanded = true;
                ui.home_focus = destination == "memory" ? "guard.memory" : "home.guard";
            }
            if (destination == "wifi") {
                ui.settings_wifi_expanded = true;
                ui.home_focus = "wifi.autoJoin";
            }
        }
        ui.show_password = false;
        ui.reload_account_inputs = true;
        request_rebuild();
    }
    window->sync_updates();
    window->show_and_focus();
    if (ui.network_edit_pending() && ui.network_edit_matches(ui.overlays.back())) window->set_focus("memory.name", true);
    if (ui.overlays.empty() && destination == "account") window->set_focus("account.account", true);
    if (ui.overlays.empty() && destination == "updates" && !ui.update_available)
        window->set_focus("settings.updates.check", true);
    if (ui_.anchored && ui_.overlays.empty()) hide_to_tray();
}

bool MainWindow::confirm_settings_change(const std::string& destination) {
    if (!owner_ || ui_.tool != "settings" || ui_.settings_tab != 0 || !ui_.overlays.empty()) return false;
    const auto state = app_->snapshot();
    if (!state.unsaved_changes) return false;
    ui_.show_password = false;
    account_change_ = AccountChange{destination, app_->draft_revision(), state.epoch, state.generation, state.area};
    open_overlay("settingsDirty");
    return true;
}

void MainWindow::resolve_settings_change(bool save) {
    if (!owner_ || ui_.tool != "settings" || ui_.settings_tab != 0 || !account_change_ ||
        ui_.overlays.size() != 1 || ui_.overlays.back() != "settingsDirty") return;
    const auto request = *account_change_;
    close_overlay();
    const auto state = app_->snapshot();
    if (!ui_.overlays.empty() || request.draft != app_->draft_revision() || request.epoch != state.epoch ||
        request.generation != state.generation || request.area != state.area || !state.unsaved_changes) return;
    if (save) {
        if (!compact_settings_save_account(*ctx_)) return;
    } else {
        compact_settings_discard_account(*ctx_);
    }
    if (!ui_.overlays.empty() || app_->snapshot().unsaved_changes) return;
    restore_focus_.clear();
    if (request.target == "close") return close_tool(true);
    if (request.target == "tutorial") return navigate_compact("tutorial");
    if (request.target == "updates" || request.target == "website") return open_tool("settings", request.target);
    if (request.target == "settingsTab.1" || request.target == "settingsTab.2") {
        ui_.settings_tab = request.target == "settingsTab.1" ? 1 : 2;
        if (ui_.tutorial_visible) return show_tutorial_step(first_settings_guide_step(ui_.settings_tab));
        // 确认框打断了方向键切页。重建后焦点应落在已选标签，避免回车误关窗口。
        restore_focus_ = "settings.tab." + std::to_string(ui_.settings_tab);
    }
    ui_.home_focus = "page.start";
    request_rebuild();
}

void MainWindow::close_tool(bool animate) {
    if (!owner_ || hiding_) return;
    if (ui_.tutorial_visible) return finish_tutorial();
    const auto back = std::exchange(tool_return_, ToolReturn{});
    const bool return_active = back.window && GetActiveWindow() == hwnd_ &&
                               (offline_smoke_ || GetForegroundWindow() == hwnd_);
    if (ui_.tool == "settings") app_->cancel_pending_panel_login(AppController::LoginOrigin::settings);
    hiding_ = true;
    sheet_exit_.reset();
    end_presentation();
    dismiss_info();
    const bool fade = animate && (!offline_smoke_ || exercise_controls_) && !reduce_motion_ &&
        !visuals_paused() && !palette_.high_contrast && !composing_ && ui_.overlays.empty() &&
        !owner_->quitting_ && compact_window_.begin_tool_exit(hwnd_);
    if (fade) {
        // EDIT 与无障碍节点立即退出。画面沿用现有布局，密码只绘制掩码。
        edits_waiting_ = true;
        prepare_field_previews();
        if (!edit_id(GetFocus()).empty()) SetFocus(hwnd_);
        for (const auto& [id, edit] : edits_) ShowWindow(edit, SW_HIDE);
        edits_waiting_ = false;
    }
    if (ui_.tool == "proxyAssistant" || std::find(ui_.overlays.begin(), ui_.overlays.end(), "proxyAssistant") != ui_.overlays.end()) {
        app_->close_proxy_assistant();
        app_->cancel_compat();
    }
    if (ui_.network_edit_pending()) {
        // Hide the editor with the same target and validation snapshot, but
        // reject callbacks taken before this window closed.
        ++ui_.confirmation_serial;
    } else {
        ui_.overlays.clear();
        overlay_focus_.clear();
        ui_.clear_network_edit();
    }
    interaction_ = {};
    account_change_.reset();
    ui_.settings_edit_account = false;
    ui_.show_password = false;
    ui_.reload_account_inputs = true;
    ui_.help_search.clear();
    ui_.collapsed_help_matches.clear();
    ui_.reset_about_presentation();
    if (return_active) {
        auto* source = owner_;
        for (const auto& [id, tool] : owner_->tools_) {
            if (tool && tool->hwnd_ == back.window) source = tool.get();
        }
        if (source->hwnd_ == back.window && source->presentation_ == back.presentation &&
            source->host_interactive() && !source->composing_ && !CompactWindow::has_visible_owner_popup(back.window)) {
            SetActiveWindow(back.window);
            if (GetActiveWindow() == back.window && !back.focus.empty())
                source->set_focus(back.focus, source->keyboard_cues_);
        }
    }
    // 兜底时钟只处理本轮关闭。快速重开后，消息队列中可能还有上一轮的计时通知。
    if (fade) dismiss_after_ = GetTickCount64() + 350;
    if (!fade || !SetTimer(hwnd_, tool_exit_timer, 350, nullptr)) finish_tool_exit();
    else InvalidateRect(hwnd_, nullptr, FALSE);
    clear_account_edits();
    clear_edit("memory.name");
    clear_edit("help.search");
    ui_.clear_website_details();
    visible_edits_.clear();
    if (ui_.tool == "settings") owner_->ui_.home_form_suspended = false;
    if (!owner_->quitting_) owner_->request_rebuild();
}

void MainWindow::finish_tool_exit() {
    KillTimer(hwnd_, tool_exit_timer);
    ShowWindow(hwnd_, SW_HIDE);
    compact_window_.stop_animation(hwnd_);
    hiding_ = false;
}

void MainWindow::show_test_result(const char* message) {
    ui_.test_notice_feedback = message;
    if (!SetTimer(hwnd_, test_result_timer, 6000, nullptr)) ui_.test_notice_feedback.clear();
    request_rebuild();
}

void MainWindow::navigate_compact(const std::string& destination, bool from_tray) {
    auto& main = owner_ ? *owner_ : *this;
    if (quitting_ || main.quitting_ || !app_) return;
    if (destination == "settingsTab.1" || destination == "settingsTab.2") {
        confirm_settings_change(destination);
        return;
    }
    if (destination == "saveAccountEdits" || destination == "discardAccountEdits")
        return resolve_settings_change(destination == "saveAccountEdits");
    if (destination == "taskbarSettings" || destination == "wirelessSettings" || destination == "locationSettings") {
        if (offline_smoke_ || read_only_ || !ui_.overlays.empty()) return;
        const wchar_t* uri = destination == "taskbarSettings" ? L"ms-settings:taskbar" :
            destination == "wirelessSettings" ? L"ms-settings:network-wifi" : L"ms-settings:privacy-location";
        const auto result = ShellExecuteW(hwnd_, L"open", uri, nullptr, nullptr, SW_SHOWNORMAL);
        if (destination == "taskbarSettings" && reinterpret_cast<INT_PTR>(result) > 32)
            reveal_taskbar_icon();
        return;
    }
    if (destination == "minimizeWindow" || destination == "maximizeWindow") {
        if (ui_.anchored || !ui_.overlays.empty()) return;
        if (destination == "maximizeWindow") return toggle_panel_width();
        SendMessageW(hwnd_, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        return;
    }
    if (destination == "reviewAutomaticArea" || destination == "reviewPanelArea") {
        const auto current = main.app_->snapshot();
        const bool enable = destination == "reviewAutomaticArea";
        if ((!main.ui_.home_area_pending(current) && !main.app_->account_area_review_required()) ||
            !main.ui_.overlays.empty() || main.ui_.tutorial_visible || current.read_only ||
            current.sleeping || current.busy || (enable && current.mode == MonitoringMode::recover)) return;
        const auto settings = main.tools_.find("settings");
        if (settings != main.tools_.end() && settings->second && IsWindowVisible(settings->second->hwnd_)) {
            auto& tool = *settings->second;
            if (!tool.ui_.overlays.empty() || tool.composing_ || !IsWindowEnabled(tool.hwnd_))
                return tool.show_and_focus();
            tool.close_tool();
        }
        compact_review_pending_area(*main.ctx_, enable);
        main.show_and_focus();
        return;
    }
    if (destination == "back") { back_compact(); return; }
    if (destination == "clearHelpSearch") {
        ui_.help_search.clear();
        ui_.collapsed_help_matches.clear();
        if (auto search = edits_.find("help.search"); search != edits_.end()) {
            clear_edit("help.search");
            SetFocus(search->second);
        }
        scene_.layers[0].scroll = 0;
        request_rebuild();
        return;
    }
    if (destination == "more") {
        const auto* button = scene_.find("compact.more");
        if (!button || !ui_.overlays.empty() || owner_ || offline_smoke_) return;
        const auto rect = scene_.visible_rect(*button);
        POINT anchor{static_cast<LONG>(std::round(rect.right * host_scale())),
                     static_cast<LONG>(std::round(rect.bottom * host_scale()))};
        ClientToScreen(hwnd_, &anchor);
        auto snapshot = app_->snapshot();
        snapshot.busy = snapshot.busy || app_->system_connectivity_running() || app_->wifi_searching();
        const auto shown = presentation_;
        const auto origin = tray_.show_more(hwnd_, snapshot, anchor.x, anchor.y, ui_.was_showing_history, ui_.was_showing_details);
        if (origin && shown == presentation_) menu_login(*origin);
        return;
    }
    if (destination == "testUpdateNotice") {
        if (!main.updates_ || read_only_ || offline_smoke_ || !ctx_ || !owner_ ||
            ui_.tool != "settings" || !ui_.overlays.empty()) return;
        show_test_result(main.tray_.notice_pending() ? "update.testBusy" :
            main.tray_.test_notice() ? "update.testSent" : "update.testFailed");
        return;
    }
    if (destination == "toggleNotifications" || destination == "toggleUpdates" ||
        destination == "checkUpdates" || destination == "releasePage" || destination == "dismissUpdate") {
        if (!main.updates_ || read_only_ || offline_smoke_) return;
        auto& service = *main.updates_;
        if (destination == "toggleNotifications") service.set_notifications(!service.state().notifications_enabled);
        else if (destination == "toggleUpdates") service.set_updates(!service.state().updates_enabled);
        else if (destination == "releasePage" || destination == "dismissUpdate") {
            const auto& state = service.state();
            if (state.checking || ui_.update_offer_id != state.offer_id ||
                ui_.update_version != win::widen(state.version)) return main.refresh_windows();
            if (destination == "releasePage") {
                if (!state.installing && !service.open_release()) open_tool("settings", "updates");
            }
            else if (state.announce && !service.dismiss() && ctx_) {
                ctx_->copied("home.update.dismissFailed");
            }
        }
        else {
            if (!owner_ || ui_.tool != "settings") open_tool("settings", "updates");
            if (!service.state().installing) service.check();
        }
        main.refresh_windows();
        return;
    }
    if (destination == "help" || destination == "about" || destination == "proxyAssistant")
        return open_tool(destination, destination);
    if (destination == "account" || destination == "settings" || destination == "wifi" || destination == "updates" ||
        destination == "website" || destination == "guard" || destination == "memory")
        return open_tool("settings", destination);
    if (owner_) {
        if (destination == "tutorial") {
            if (confirm_settings_change(destination)) return;
            if (!main.ui_.overlays.empty()) return main.show_and_focus();
            tool_return_ = {};
            close_tool();
            return main.open_overlay(destination);
        }
        main.show_and_focus();
        main.navigate_compact(destination);
        return;
    }
    if (from_tray) {
        dismiss_info();
        if (!ui_.overlays.empty() || ui_.tutorial_visible) return show_and_focus();
    }
    if (!ui_.overlays.empty()) return;
    if (ui_.tutorial_visible && (destination == "records" || destination == "network")) {
        const bool already = destination == "records" ? ui_.page == Page::records : ui_.advanced_network;
        return show_tutorial_step(guide_step(already ? "more" : destination == "records" ? "history" : "network"));
    }
    const bool leaving_history = ui_.page == Page::records && destination != "showRecords" && destination != "search";
    const bool entering = from_tray && (!IsWindowVisible(hwnd_) || IsIconic(hwnd_));
    if (entering) {
        if (!IsIconic(hwnd_)) ui_.anchored = locate_tray_icon(0, NIN_KEYSELECT);
        ui_.page = Page::connection;
        ui_.advanced_network = false;
    } else if (!IsWindowVisible(hwnd_) || IsIconic(hwnd_)) show_and_focus();
    const bool wide = !ui_.auto_login_prompt && scene_.right_pane.has_value();
    const bool current_history = !ui_.auto_login_prompt && ui_.page == Page::records;
    const bool current_details = !ui_.auto_login_prompt && ui_.advanced_network;
    if (destination == "home" || (wide && (current_history || current_details) &&
        (destination == "network" || destination == "records"))) {
        ui_.page = Page::connection;
        ui_.advanced_network = false;
        ui_.set_history_hover();
    } else if (destination == "network" || destination == "network.0" || destination == "network.1" || destination == "network.2") {
        ui_.advanced_network = destination != "network" || !current_details;
        ui_.page = Page::connection;
        if (ui_.advanced_network) {
            if (destination != "network") ui_.detail_station = destination.back() - '0';
            else {
                const auto snap = app_->snapshot();
                ui_.detail_station = compact_initial_station(read_state(*app_, ui_, snap), snap);
            }
        }
    } else if (destination == "records" || destination == "showRecords" || destination == "search") {
        ui_.page = destination == "records" && current_history ? Page::connection : Page::records;
        ui_.advanced_network = false;
        if (destination == "search") {
            ui_.history_searching = true;
            ui_.home_focus = "records.search";
        }
    }
    const bool inspecting = ui_.advanced_network && !entering && !ui_.history_searching &&
        ui_.search.empty() && ui_.history_selection.has_value();
    if (ui_.page != Page::records && !inspecting &&
        (leaving_history || (current_details && ui_.history_selection))) {
        ui_.history_searching = false;
        ui_.search.clear();
        ui_.history_selection.reset();
        ui_.history_scroll = 0;
        ui_.history_limit = 8;
        ui_.history_offset = 0;
        if (ui_.was_showing_history && !scene_.layers.empty()) scene_.layers.front().scroll = 0;
        clear_edit("records.search");
    }
    ui_.auto_login_prompt = false;
    ui_.show_password = false;
    ui_.set_history_hover();
    interaction_ = {};
    if (keyboard_cues_ && !ui_.history_searching) {
        restore_focus_ = ui_.page == Page::records ? "records.filter" :
            !ui_.advanced_network ? "compact.more" :
            ui_.detail_station == 0 ? "network.station.access" :
            ui_.detail_station == 1 ? "network.station.campus" : "network.station.internet";
    }
    if (entering) show_and_focus();
    else request_rebuild();
}

bool MainWindow::back_compact() {
    if (!ui_.overlays.empty() && ui_.network_edit_matches(ui_.overlays.back())) {
        close_name_editor(*ctx_);
        return true;
    }
    if (!ui_.overlays.empty() || ui_.tutorial_visible) { close_overlay(); return true; }
    if (!ui_.help_search.empty()) { navigate_compact("clearHelpSearch"); return true; }
    if (owner_) {
        if (ui_.tool == "about" && ui_.licenses_expanded) {
            if (!ui_.expanded_licenses.empty()) ui_.expanded_licenses.clear();
            else ui_.licenses_expanded = false;
            ui_.home_focus = "about.licenses.disclosure";
            request_rebuild();
            return true;
        }
        if (ui_.tool == "settings" && ui_.settings_tab == 0) {
            if (ui_.settings_guard_expanded) {
                ui_.settings_guard_expanded = false;
                ui_.home_focus = "settings.guard.disclosure";
                request_rebuild();
                set_focus("settings.guard.disclosure", true);
                return true;
            }
            if (confirm_settings_change("collapse")) return true;
            if (ui_.settings_edit_account) {
                ui_.show_password = ui_.settings_edit_account = false;
                ui_.home_focus = "account.change";
                request_rebuild();
                return true;
            }
        }
        if (ui_.tool == "proxyAssistant" && app_->compat().running) {
            app_->cancel_compat();
            request_rebuild();
            return true;
        }
        close_tool(true);
        return true;
    }
    if (ui_.was_showing_history && ui_.history_searching && close_history_layer(ui_)) {
        ui_.home_focus = "records.openSearch";
        request_rebuild();
        return true;
    }
    if (ui_.auto_login_prompt) {
        if (compact_defer_account_edits(*ctx_)) {
            restore_focus_ = "compact.more";
            request_rebuild();
        } else {
            activate(ui_.home_enable_after_save ? "account.later" : "account.cancel");
        }
        return true;
    }
    if (ui_.was_showing_history && close_history_layer(ui_)) {
        request_rebuild();
        return true;
    }
    if (ui_.advanced_network || ui_.page != Page::connection) {
        restore_focus_ = "compact.more";
        navigate_compact("home");
        return true;
    }
    // A busy footer is also visible under history and details. Only the home
    // page owns the Escape shortcut for a foreground check or a Wi-Fi search.
    if (const auto id = app_->active_check()) {
        if (!offline_smoke_ || app_->offline_smoke()) app_->cancel_check(id);
        request_rebuild();
        return true;
    }
    if (ui_.home_presentation && ui_.home_presentation->cancel) {
        if (app_->cancel_pending_panel_login()) {
            request_rebuild();
            return true;
        }
        // A background probe can enter authentication between reading a
        // snapshot and cancelling. Reserve broad cancellation for an explicit
        // button click or an independent, credential-free verification.
        const auto snap = app_->snapshot();
        if (app_->wifi_searching() || snap.verifying_memory ||
            (snap.verifying_campus && !snap.auto_verifying_campus)) {
            for (auto id : {"home.action.cancelWiFi", "home.action.cancel", "home.cancel"}) {
                const auto* action = scene_.find(id);
                if (action && action->enabled) {
                    if (!offline_smoke_) compact_check(*ctx_, ui_.home_presentation->revision, true, false, true);
                    return true;
                }
            }
        }
    }
    hide_to_tray();
    return true;
}

void MainWindow::refresh_shortcuts() {
    if (!ui_.overlays.empty() || composing_) return;
    auto& main = owner_ ? *owner_ : *this;
    if (!main.ui_.overlays.empty() || (offline_smoke_ && (!app_->offline_smoke() ||
        !main.ctx_ || &main.ctx_->app != app_.get()))) return;
    const auto snap = app_->snapshot();
    const bool full = GetKeyState(VK_SHIFT) < 0;
    if (snap.busy_kind == OperationKind::automatic && snap.status == EngineStatus::checking) {
        // The controller atomically rechecks that discovery/submission has
        // not begun and cancels only the automatic probe before queuing ours.
        const auto now = GetTickCount64();
        if (main.ui_.home_last_check && now - main.ui_.home_last_check < 400) return;
        if (full ? app_->check_complete() : app_->check()) {
            main.ui_.home_last_check = now;
            main.request_rebuild();
        }
        return;
    }
    const auto state = read_state(*app_, main.ui_, snap);
    if (!state.refresh_enabled || state.cancel) return;
    compact_check(*main.ctx_, state.revision, false, full);
}

void MainWindow::refresh_windows() {
    if (owner_) return owner_->refresh_windows();
    if (!app_ || quitting_) return;
    sync_updates();
    MainWindow* first = nullptr;
    if (!app_->diagnostics_export_feedback().empty() && last_export_announcement_ != app_->diagnostics_export_revision()) {
        const auto settings = tools_.find("settings");
        if (settings != tools_.end() && settings->second && settings->second->host_interactive() &&
            GetAncestor(GetFocus(), GA_ROOT) == settings->second->hwnd_) {
            first = settings->second.get();
            first->sync_updates();
            first->request_rebuild();
        }
    }
    request_rebuild();
    for (const auto& [id, window] : tools_) {
        if (!window || window.get() == first || !IsWindowVisible(window->hwnd_)) continue;
        window->sync_updates();
        window->request_rebuild();
    }
    update_tray();
}

void MainWindow::sync_updates() {
    const auto& service = owner_ ? owner_->updates_ : updates_;
    if (!service) {
        ui_.updates_enabled = ui_.update_preferences_writable = false;
        return;
    }
    const auto& state = service->state();
    if (ui_.update_offer_id != state.offer_id || ui_.update_checking != state.checking ||
        ui_.update_can_install != state.can_install || ui_.update_installing != state.installing) {
        std::erase(pending_activations_, "settings.updates.install");
        std::erase(pending_activations_, "settings.updates.open");
        if (ui_.copied.starts_with("update.")) ui_.copied.clear();
    }
    ui_.update_offer_id = state.offer_id;
    ui_.update_notes = state.notes;
    ui_.update_installing = state.installing;
    ui_.update_can_install = state.can_install;
    ui_.updates_enabled = state.updates_enabled;
    ui_.update_preferences_writable = state.writable;
    ui_.notifications_enabled = state.notifications_enabled;
    ui_.update_message = state.message;
    ui_.update_checking = state.checking;
    ui_.update_background_checking = state.background_checking;
    ui_.update_available = state.available;
    ui_.update_dismissed = !state.announce;
    ui_.update_version = win::widen(state.version);
}

void MainWindow::schedule_updates() {
    if (!updates_ || quitting_) return;
    KillTimer(hwnd_, kCheckUpdates);
    const auto state = app_->snapshot();
    const auto now = AppController::wall_now();
    const auto system = app_->system_probe_display();
    const bool online = !state.sleeping && app_->observing_network() &&
        ((state.online && compact_fresh(app_->last_checked(), now)) ||
         (system.report && system.report->online() && compact_fresh(system.stamp, now)));
    if (updates_->tick(online) && !refresh_queued_)
        refresh_queued_ = PostMessageW(hwnd_, kRefreshWindows, 0, 0) != FALSE;
    if (updates_->state().checking || updates_->state().installing) {
        SetTimer(hwnd_, kCheckUpdates, 10000, nullptr);
    } else if (online) {
        if (const auto seconds = updates_->seconds_until_check())
            SetTimer(hwnd_, kCheckUpdates, 1000 * std::clamp(*seconds, 1u, 900u), nullptr);
    }
}

void MainWindow::update_notices(const EngineSnapshot& snap, const CompactStatus& state) {
    if (!updates_) return;
    KillTimer(hwnd_, kNoticeRetry);
    const auto& update = updates_->state();
    if (!pending_update_banner_.empty() && (!update.announce || pending_update_banner_ != update.version)) {
        tray_.withdraw(Tray::Notice::update);
        pending_update_banner_.clear();
    }
    const auto visible = [](HWND window) { return IsWindowVisible(window) && !IsIconic(window); };
    const bool foreground = visible(hwnd_) || std::any_of(tools_.begin(), tools_.end(), [&](const auto& item) {
        return item.second && visible(item.second->hwnd_);
    });
    if (tray_.update_issue(snap, state, update.notifications_enabled, foreground)) {
        pending_update_banner_.clear();
    } else if (tray_.ready() && update.notify) {
        if (tray_.announce_update(update.version)) pending_update_banner_ = update.version;
        if (const auto delay = tray_.retry_delay())
            SetTimer(hwnd_, kNoticeRetry, static_cast<UINT>(std::clamp<ULONGLONG>(*delay, 1000, 300000)), nullptr);
    }
}

void MainWindow::stop_signal_timer() {
    if (signal_timer_armed_) compact_window_.stop_track(CompactWindow::Track::signal);
    signal_timer_armed_ = false;
}

void MainWindow::cancel_signal() {
    ui_.set_history_hover();
    previewed_history_gap_.reset();
    if (!signal_down_ && !signal_inside_) return;
    const bool captured = signal_down_ && GetCapture() == hwnd_;
    signal_down_ = signal_inside_ = false;
    pressed_history_.reset();
    pressed_signal_revision_.reset();
    canvas_.signal_pointer(SignalPointer::cancel, 0, 0);
    if (captured) ReleaseCapture();
}

bool MainWindow::handle_signal(UINT message, WPARAM, LPARAM lparam) {
    if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE || message == WM_MOUSELEAVE) {
        if (message == WM_MOUSELEAVE && signal_down_) return false;
        if (!signal_inside_ && !signal_down_ && !ui_.history_hover) return false;
        const bool hovered = ui_.history_hover.has_value();
        cancel_signal();
        if (hovered) request_rebuild();
        else update_signal_timer();
        return false;
    }
    if (!scene_.signal_input || visuals_paused() || !host_interactive() || scene_.top_layer() || compact_window_.dragging()) {
        if (signal_down_) {
            cancel_signal();
            update_signal_timer();
            return message == WM_LBUTTONUP;
        }
        return false;
    }
    const auto* widget = scene_.find("home.signal");
    if (!widget) return false;
    const auto rect = scene_.visible_rect(*widget);
    const auto scale = host_scale();
    const float x = GET_X_LPARAM(lparam) / scale, y = GET_Y_LPARAM(lparam) / scale;
    const bool inside = scene_.contains_widget(*widget, x, y);
    const float local_x = x - rect.left, local_y = y - rect.top;
    const auto history = scene_.signal_input->history;
    const double width = rect.right - rect.left;
    const bool actionable = !history && widget->enabled && widget->action;
    if (message == WM_LBUTTONDOWN && inside) {
        dismiss_info();
        pressed_history_ = history;
        previewed_history_gap_.reset();
        pressed_signal_revision_.reset();
        signal_down_ = signal_inside_ = true;
        if (actionable && ui_.home_presentation) pressed_signal_revision_ = ui_.home_presentation->revision;
        SetCapture(hwnd_);
        if (GetCapture() != hwnd_) {
            cancel_signal();
            update_signal_timer();
            return true;
        }
        if (history) {
            const auto point = history_preview(ui_, *history, local_x, width);
            previewed_history_gap_ = point.gap;
            if (ui_.set_history_hover(point.sample,point.gap)) request_rebuild();
        } else if (canvas_.signal_pointer(SignalPointer::press, local_x, local_y)) update_signal_timer();
        return true;
    }
    if (message == WM_MOUSEMOVE) {
        if (history) {
            const auto next = inside ? history_preview(ui_, *history, local_x, width) : HistoryPreview{};
            if (signal_down_) previewed_history_gap_ = next.gap;
            if (ui_.set_history_hover(next.sample,next.gap)) request_rebuild();
        } else if (inside || signal_inside_ || signal_down_) {
            const auto phase = signal_down_ ? SignalPointer::drag : inside ? SignalPointer::hover : SignalPointer::leave;
            if (canvas_.signal_pointer(phase, local_x, local_y)) update_signal_timer();
        }
        signal_inside_ = inside;
        return false;
    }
    if (message == WM_LBUTTONUP && signal_down_) {
        if (GetCapture() != hwnd_) {
            cancel_signal();
            update_signal_timer();
            return true;
        }
        const auto pressed = std::move(pressed_history_);
        const auto previewed = std::exchange(previewed_history_gap_, std::nullopt);
        const bool check = released_live_signal(pressed_signal_revision_,
            ui_.home_presentation ? &ui_.home_presentation->revision : nullptr, actionable && !pressed, inside);
        signal_down_ = false;
        signal_inside_ = false;
        const bool hovered = ui_.history_hover.has_value();
        ui_.set_history_hover();
        ReleaseCapture();
        if (pressed || history) {
            const auto gap = released_history_gap(pressed, history, previewed, hovered && inside, local_x, width);
            if (gap) ui_.home_focus = select_history_gap(ui_, *gap);
            if (hovered || gap) request_rebuild();
        } else {
            canvas_.signal_pointer(SignalPointer::release, local_x, local_y);
            if (check) activate("home.signal");
            update_signal_timer();
        }
        return true;
    }
    return false;
}

bool MainWindow::handle_compact_message(UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
        case WM_NCMOUSEMOVE:
            if (tooltip_ && !owner_ && wparam == HTCAPTION && !GetCapture() && host_interactive()) {
                MSG move{};
                move.hwnd = hwnd_;
                move.message = WM_MOUSEMOVE;
                move.time = static_cast<DWORD>(GetMessageTime());
                move.pt = {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                POINT client = move.pt;
                if (!ScreenToClient(hwnd_, &client)) break;
                move.lParam = MAKELPARAM(client.x, client.y);
                TRACKMOUSEEVENT leave{sizeof(TRACKMOUSEEVENT), TME_LEAVE | TME_NONCLIENT, hwnd_, 0};
                TrackMouseEvent(&leave);
                SendMessageW(tooltip_, TTM_RELAYEVENT, 0, reinterpret_cast<LPARAM>(&move));
            }
            break;
        case WM_NCMOUSELEAVE:
        case WM_NCLBUTTONDOWN:
            if (tooltip_) SendMessageW(tooltip_, TTM_POP, 0, 0);
            break;
        case WM_ACTIVATE:
            if (LOWORD(wparam) == WA_INACTIVE) {
                const bool hovered = ui_.history_hover.has_value();
                cancel_signal();
                if (visible_edits_.count("account.password")) {
                    pending_activations_.clear();
                    if (access_) access_->invalidate_nodes();
                    // A menu or modal dialog may defer the next layout.
                    if (const auto field = edits_.find("account.password"); ui_.show_password && field != edits_.end()) {
                        SendMessageW(field->second, EM_SETPASSWORDCHAR, 0x25CF, 0);
                        InvalidateRect(field->second, nullptr, TRUE);
                    }
                }
                if (ui_.show_password || hovered) {
                    ui_.show_password = false;
                    request_rebuild();
                }
            }
            if (scene_.signal_input) update_signal_timer();
            break;
        case WM_SHOWWINDOW:
            if (!wparam) {
                cancel_signal();
                if (tooltip_) SendMessageW(tooltip_, TTM_POP, 0, 0);
            }
            break;
        case WM_CLOSE:
            if (owner_) {
                if (!ui_.overlays.empty() && !ui_.network_edit_pending()) return back_compact();
                if (!confirm_settings_change("close")) close_tool(true);
                return true;
            }
            break;
        case WM_DESTROY:
            cancel_signal();
            stop_visual_timers();
            unwatch_visibility();
            if (tooltip_) { DestroyWindow(tooltip_); tooltip_ = nullptr; }
            if (owner_) {
                compact_window_.stop_animation(hwnd_);
                info_.reset();
                if (access_) access_->disconnect();
                return true;
            }
            break;
        case WM_TIMER:
            if (wparam == test_result_timer && owner_) {
                KillTimer(hwnd_, test_result_timer);
                ui_.test_notice_feedback.clear();
                last_test_result_.clear();
                request_rebuild();
                return true;
            }
            if (wparam == kNoticeRetry && !owner_) {
                KillTimer(hwnd_, kNoticeRetry);
                if (!quitting_) refresh_windows();
                return true;
            }
            if (wparam == kCheckUpdates) { schedule_updates(); return true; }
            break;
        case kRefreshWindows:
            refresh_queued_ = false;
            refresh_windows();
            return true;
        case kMsgUpdates:
            if (updates_ && updates_->collect()) refresh_windows();
            return true;
        case WM_TIMECHANGE:
            refresh_windows();
            return true;
        case WM_MOUSEMOVE: case WM_MOUSELEAVE:
        case WM_LBUTTONDOWN: case WM_LBUTTONUP:
        case WM_CANCELMODE: case WM_CAPTURECHANGED:
            return handle_signal(message, wparam, lparam);
        case WM_KEYDOWN:
            if ((lparam & (1LL << 30)) && (wparam == VK_RETURN || wparam == VK_SPACE || wparam == VK_ESCAPE ||
                wparam == VK_F5 || GetKeyState(VK_CONTROL) < 0)) return true;
            break;
        case kMsgTray: {
            const auto event = LOWORD(lparam);
            const auto notice = tray_.balloon_event(event);
            if (!notice || owner_ || quitting_ || offline_smoke_) break;
            const bool clicked = event == NIN_BALLOONUSERCLICK;
            if (*notice == Tray::Notice::test && event == NIN_BALLOONSHOW) {
                const auto item = tools_.find("settings");
                if (item != tools_.end() && item->second && item->second->ui_.test_notice_feedback == "update.testSent")
                    item->second->show_test_result("update.testShown");
            }
            if (*notice == Tray::Notice::update && updates_ && (event == NIN_BALLOONSHOW || clicked) &&
                updates_->state().version == pending_update_banner_) {
                updates_->mark_notified();
                KillTimer(hwnd_, kNoticeRetry);
            }
            if (event != NIN_BALLOONSHOW) {
                pending_update_banner_.clear();
                PostMessageW(hwnd_, kRefreshWindows, 0, 0);
            }
            if (clicked && *notice != Tray::Notice::connection) {
                if (!tray_.menu_open() && IsWindowEnabled(hwnd_)) open_tool("settings", "updates");
                return true;
            }
            break;
        }
    }
    return false;
}

void MainWindow::rebuild_tooltips() {
    if (offline_smoke_ || !hwnd_) return;
    if (!tooltip_) {
        tooltip_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE, TOOLTIPS_CLASSW, nullptr,
            WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
            hwnd_, nullptr, instance_, nullptr);
        if (!tooltip_) return;
    }
    TOOLINFOW info{};
    info.cbSize = sizeof info;
    info.hwnd = hwnd_;
    info.uFlags = TTF_SUBCLASS;
    for (UINT_PTR i = 0; i < tooltip_content_.size(); ++i) {
        info.uId = i + 1;
        SendMessageW(tooltip_, TTM_DELTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    }
    tooltip_content_.clear();
    tooltip_content_.reserve(scene_.widgets.size());
    const float scale = host_scale();
    SendMessageW(tooltip_, TTM_SETMAXTIPWIDTH, 0, static_cast<LPARAM>(260 * scale));
    for (const auto& w : scene_.widgets) {
        if (w.layer != scene_.top_layer()) continue;
        const auto label = compact_tooltip_text(w);
        if (label.empty()) continue;
        auto rect = scene_.visible_rect(w);
        if (w.scrolls) {
            const auto view = scene_.viewport(w);
            rect.top = std::max(rect.top, view.top);
            rect.bottom = std::min(rect.bottom, view.bottom);
        }
        if (rect.top >= rect.bottom || rect.right <= rect.left) continue;
        info.rect = {static_cast<LONG>(rect.left * scale), static_cast<LONG>(rect.top * scale),
                     static_cast<LONG>(rect.right * scale), static_cast<LONG>(rect.bottom * scale)};
        tooltip_content_.emplace_back(label);
        info.uId = tooltip_content_.size();
        info.lpszText = tooltip_content_.back().data();
        SendMessageW(tooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&info));
    }
}

}  // namespace szu::app
