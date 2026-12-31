#include "main_window.hpp"
#include "../tests/compact_hidden_access_checks.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <imm.h>
#include <oleacc.h>
#include <windowsx.h>
#include <wrl/client.h>
#include <wingdi.h>
#include <wtsapi32.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <utility>

#include "../resources/resource.h"
#include "installation.hpp"
#include "compact_motion.hpp"
#include "compact_home.hpp"
#include "compact_history.hpp"
#include "compact_settings.hpp"
#include "compact_status.hpp"
#include "record_feedback.hpp"
#include "dialog_window.hpp"
#include "menu_flyout.hpp"
#include "license_documents.hpp"
#include "shared_copy.hpp"
#include "shared_icons.hpp"
#include "shared_tokens.hpp"
#include "szu_kit.hpp"
#include "szu/win/system.hpp"
#include "text_rendering_policy.hpp"
#include "window_frame.hpp"

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "oleacc.lib")
#pragma comment(lib, "gdi32.lib")

namespace szu::app {

namespace {
constexpr UINT_PTR kTimerExpiry = 13;
constexpr UINT_PTR kTimerPaintRetry = 15;
constexpr UINT_PTR kTimerHistory = 16;
constexpr UINT_PTR kTimerRenderer = 17;
bool needs_wide_page(const UiState& ui) {
    return ui.page == Page::settings || !ui.overlays.empty();
}

SIZE tool_size(const UiState& ui) {
    if (ui.tool == "about") return {design::size::about_width, design::size::about_height};
    if (ui.tool == "help") return {design::size::help_width, design::size::help_height};
    if (ui.tool == "proxyAssistant") return {design::size::direct_width, design::size::direct_height};
    return {CompactWindow::utility_width, CompactWindow::utility_height};
}

EngineSnapshot menu_state(const AppController& app) {
    auto s = app.snapshot();
    s.busy = s.busy || app.system_connectivity_running() || app.wifi_searching();
    return s;
}

bool compact_shortcut(WPARAM key) {
    if (GetKeyState(VK_CONTROL) >= 0 || GetKeyState(VK_MENU) < 0) return false;
    return key == 'Q' || key == 'R' || key == 'F' || key == 'I' || key == 'W' || key == 'L' ||
           key == 'Y' || key == VK_OEM_COMMA || (key >= '1' && key <= '3');
}

POINT tray_fallback(const Tray& tray, WPARAM position, UINT event) {
    POINT point{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
    if (!tray.version4() || event == NIN_KEYSELECT || (point.x == -1 && point.y == -1)) GetCursorPos(&point);
    return point;
}

std::wstring window_text(HWND edit) {
    const int length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    if (length > 0) GetWindowTextW(edit, text.data(), length + 1);
    text.resize(static_cast<std::size_t>(length));
    return text;
}
}  // namespace

MainWindow::MainWindow(HINSTANCE instance, bool read_only, bool background, bool offline_smoke, int timeout_ms)
    : instance_(instance), read_only_(read_only), background_(background), offline_smoke_(offline_smoke), smoke_timeout_ms_(timeout_ms) {}

MainWindow::~MainWindow() {
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    if (edit_font_) DeleteObject(edit_font_);
}

bool MainWindow::create() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof wc;
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &MainWindow::window_proc;
    wc.hInstance = instance_;
    wc.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(IDI_APP));
    wc.hIconSm = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                               GetSystemMetrics(SM_CYSMICON), 0));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = offline_smoke_ ? L"SZUConnect.OfflineSmoke.MainWindow.v1" : read_only_ ? L"SZUConnect.Observe.MainWindow.v1" : kWindowClass;
    if (!RegisterClassExW(&wc)) return false;
    const int dpi = static_cast<int>(GetDpiForSystem());
    std::wstring title = win::widen(copy::text("app.name"));
    if (read_only_) title += L"（" + win::widen(copy::text("settings.readOnlyMode")) + L"）";
    hwnd_ = CreateWindowExW(0, wc.lpszClassName, title.c_str(), CompactWindow::host_style, 0, 0,
                            MulDiv(CompactWindow::width, dpi, 96), MulDiv(CompactWindow::height, dpi, 96), nullptr,
                            nullptr, instance_, this);
    return hwnd_ != nullptr;
}

void MainWindow::show() { show_from_shell(false); }

int MainWindow::run() {
    MSG message{};
    BOOL got;
    while ((got = GetMessageW(&message, nullptr, 0, 0)) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (got == -1) { exit_code_ = 1; smoke_result_.failure = "messageLoopFailed"; if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_); return 1; }
    return static_cast<int>(message.wParam);
}

LRESULT CALLBACK MainWindow::window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    MainWindow* self = nullptr;
    if (message == WM_NCCREATE) {
        auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
        self = static_cast<MainWindow*>(create->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    } else {
        self = reinterpret_cast<MainWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self) return self->handle(message, wparam, lparam);
    return DefWindowProcW(hwnd, message, wparam, lparam);
}

bool MainWindow::size_for_client() {
    const SIZE client = owner_ ? tool_size(ui_) : SIZE{CompactWindow::width, CompactWindow::height};
    const auto size = CompactWindow::outer_size(hwnd_, static_cast<UINT>(dpi_), client.cx, client.cy);
    MONITORINFO monitor{}; monitor.cbSize = sizeof monitor;
    if (!GetMonitorInfoW(MonitorFromWindow(owner_ ? owner_->hwnd_ : hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const RECT& work = monitor.rcWork;
    const int margin = MulDiv(CompactWindow::inset, static_cast<int>(dpi_), 96);
    const int available_w = std::max(1, static_cast<int>(work.right - work.left) - 2 * margin);
    const int available_h = std::max(1, static_cast<int>(work.bottom - work.top) - 2 * margin);
    const int outer_w = std::min(static_cast<int>(size.cx), available_w);
    const int outer_h = std::min(static_cast<int>(size.cy), available_h);
    const int x = static_cast<int>(work.left) + (static_cast<int>(work.right - work.left) - outer_w) / 2;
    const int y = static_cast<int>(work.top) + (static_cast<int>(work.bottom - work.top) - outer_h) / 2;
    return SetWindowPos(hwnd_, nullptr, x, y, outer_w, outer_h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED) != FALSE;
}

bool MainWindow::resize_for_page() {
    if (compact_window_.placing()) return true;
    if (!owner_) compact_window_.prepare(hwnd_, ui_.anchored, needs_wide_page(ui_));
    return false;
}

void MainWindow::toggle_panel_width() {
    if (owner_ || ui_.anchored || needs_wide_page(ui_) || compact_window_.dragging()) return;
    if (IsZoomed(hwnd_)) {
        SendMessageW(hwnd_, WM_SYSCOMMAND, SC_RESTORE, 0);
        return;
    }
    const bool expand = width_dip() < CompactWindow::split_width ||
        width_dip() <= static_cast<float>(compact_window_.panel_width()) + 1.f;
    compact_window_.toggle_width(hwnd_, expand);
    if (!ui_.auto_login_prompt) {
        if (expand && !ui_.advanced_network && ui_.page != Page::records) return navigate_compact("showRecords");
        if (!expand) return navigate_compact("home");
    }
    request_rebuild();
}

int MainWindow::compact_content_height(const Scene& scene, const UiState& ui, bool tool) {
    const bool expanded = !tool && !ui.auto_login_prompt && (ui.page == Page::records || ui.advanced_network);
    const auto& page = scene.layers.front();
    const int footer = static_cast<int>(std::ceil(scene.compact_footer_height));
    int measured = static_cast<int>(std::ceil(scene.content_bottom() + scene.compact_footer_height));
    if (ui.page == Page::settings) return std::max(240, measured);
    if (tool) {
        if (ui.tool == "about") measured = std::max(240, measured);
        else if (ui.tool == "help") measured = static_cast<int>(tool_size(ui).cy);
        else measured = std::clamp(measured, static_cast<int>(tool_size(ui).cy), CompactWindow::utility_limit);
    } else if (expanded && (ui.page == Page::records || scene.right_pane)) {
        const int top = static_cast<int>(std::ceil(page.viewport.top - scene.compact_history_bar.height));
        measured = std::min(measured, top + CompactWindow::list_height + CompactWindow::list_toolbar + footer);
    }
    return measured;
}

void MainWindow::fit_compact_window() {
    if (compact_window_.placing() || scene_.layers.empty() || !ui_.overlays.empty()) return;
    const bool fit_page = ui_.page == Page::settings;
    const bool expanded = !owner_ && !ui_.auto_login_prompt && (ui_.page == Page::records || ui_.advanced_network);
    auto& page = scene_.layers.front();
    const int measured = compact_content_height(scene_, ui_, owner_ != nullptr);
    const bool animate = !ui_.tutorial_visible && !restore_attached_ && (!offline_smoke_ || exercise_controls_ || (owner_ && owner_->exercise_popup_)) &&
        !visuals_paused() && !reduce_motion_ &&
        !palette_.high_contrast && !limit_motion();
    // A background check can add or remove station labels while the panel is
    // opening. Keep one projection and fit the latest height at handoff.
    popup_refit_ = !fit_page && ui_.anchored && popup_.ready() && tray_transition_.opening() &&
        !ui_.auto_login_prompt && !ui_.history_searching;
    if (fit_page) {
        const CompactWindow::PageLayout layout{
            ui_.tutorial_visible ? ui_.tutorial_step : 0, ui_.page == Page::settings ? ui_.settings_tab : -1,
            scene_.find("account.account") != nullptr, ui_.settings_guard_expanded, canvas_.text_rendering_info().text_scale};
        const float target = compact_window_.fit_page(hwnd_, layout, measured, composing_ || !edit_id(GetFocus()).empty(),
                                                      animate && !composing_ && owner_ != nullptr);
        if (ui_.home_focus == "settings.guard.disclosure") {
            scroll_ = {};
            fit_guard_disclosure(scene_, target - scene_.compact_footer_height);
            ui_.home_focus.clear();
        }
    } else if (!popup_refit_)
        compact_window_.fit_content(hwnd_, ui_.anchored, expanded, measured, animate);
    page.viewport.bottom = std::max(page.viewport.top, height_dip() - scene_.compact_footer_height);
    // 高度略有不足时，优先缩小底部留白，避免出现滚动条。
    if (const float spill = page.content_height - (page.viewport.bottom - page.viewport.top);
        owner_ && !fit_page && spill > 0 && spill <= 16)
        page.content_height -= spill;
    if (scene_.right_pane) scene_.right_pane->viewport.bottom = page.viewport.bottom;
    fit_compact_station_group(scene_, height_dip(), compact_window_.resizing());
    scene_.clamp_scroll(0);
}

bool MainWindow::on_created() {
    // Only the non-editing tray host receives focus on every open. Native
    // EDIT children keep their own input contexts, including history search.
    if (!owner_) ImmAssociateContext(hwnd_, nullptr);
    smoke_result_.window_created = true;
    dpi_ = static_cast<float>(GetDpiForWindow(hwnd_));
    if (!size_for_client()) {
        smoke_result_.failure = "initialWindowSizingFailed"; exit_code_ = 1; return false;
    }
    if (!canvas_.init() || !canvas_.attach(hwnd_, dpi_)) { smoke_result_.failure = "canvasInitializationFailed"; exit_code_ = 1; return false; }
    smoke_result_.canvas_initialized = true;
    if (owner_) app_ = owner_->app_;
    else app_ = std::make_shared<AppController>(hwnd_, offline_smoke_ ? RuntimeMode::offlineSmoke : read_only_ ? RuntimeMode::observeOnly : RuntimeMode::normal);
    ctx_.reset(new ViewContext{*app_, ui_, hwnd_, [this] { request_rebuild(); }, [this](const std::string& name) { open_overlay(name); },
                               [this] { close_overlay(); },
                               [this](const std::string& id) {
                                   ui_.copied = id;
                                   ui_.copy_notice = id == "network.more" || id == "network.copy.failed"
                                       ? UiState::CopyNotice::network : UiState::CopyNotice::none;
                                   SetTimer(hwnd_, kTimerFeedback, id.starts_with("update.") ? 6000 : 2000, nullptr);
                               }, owner_ ? &owner_->ui_ : nullptr, [this](int step) { show_tutorial_step(step); },
                               [this] { finish_tutorial(true); }});
    access_ = std::make_unique<Accessibility>(*this);
    if (owner_) {
        if (!offline_smoke_ && !read_only_ && ui_.tool == "settings") {
            ctx_->install_update = [this](const std::wstring& shown, std::uint64_t offer) {
                if (!owner_->updates_ || !host_interactive() || activation_id_ != "settings.updates.install") return;
                auto& service = *owner_->updates_;
                const auto& state = service.state();
                if (state.available && state.can_install && !state.checking && !state.installing &&
                    state.offer_id == offer && win::widen(state.version) == shown) {
                    ui_.copied.clear();
                    service.install(win::narrow(shown));
                }
                owner_->refresh_windows();
            };
        }
        apply_theme();
        return true;
    }
    app_->start();
    initial_guide_ = !offline_smoke_ && app_->should_start_tutorial();
    if (initial_guide_) ui_.home_form_offered = true;
    apply_theme();
    if (!read_only_ && !offline_smoke_) {
        updates_ = std::make_unique<UpdateService>(hwnd_, false);
        sync_updates();
    }
    taskbar_created_ = RegisterWindowMessageW(L"TaskbarCreated");
    if (!offline_smoke_) {
        tray_.bind(*app_);
        update_tray(true);
        tray_.add(hwnd_, instance_);
        power_ = RegisterSuspendResumeNotification(hwnd_, DEVICE_NOTIFY_WINDOW_HANDLE);
        watch_visibility();
        if (background_ && !read_only_ && popup_motion_allowed())
            SetTimer(hwnd_, kTimerRenderer, 240, nullptr);
    }
    rebuild();
    update_tray();
    if (offline_smoke_) {
        ui_.home_form_offered = true;
        if (!SetTimer(hwnd_, 20, static_cast<UINT>(smoke_timeout_ms_), nullptr)) { smoke_result_.failure = "deadlineTimerFailed"; exit_code_ = 1; return false; }
        app_->connect();
    }
    return true;
}

float MainWindow::width_dip() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    return static_cast<float>(rc.right - rc.left) * 96.0f / dpi_;
}

float MainWindow::height_dip() const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    return static_cast<float>(rc.bottom - rc.top) * 96.0f / dpi_;
}

void MainWindow::request_rebuild() {
    if (in_action_) rebuild_requested_ = true;
    else rebuild();
}

void MainWindow::rebuild(bool prepare_hidden) {
    const auto copy_notice = std::exchange(ui_.copy_notice, UiState::CopyNotice::none);
    if (!app_ || !ctx_ || popup_drawing_ || (owner_ && hiding_)) return;
    scene_dirty_ = true;
    pending_activations_.clear();
    if (ui_.website_details && std::find(ui_.overlays.begin(), ui_.overlays.end(), "websiteResult") == ui_.overlays.end())
        ui_.clear_website_details();
    if (!ui_.auto_login_prompt && ui_.home_area_baseline && ui_.home_form_area == app_->settings().area)
        ui_.finish_home_area();
    if (observed_draft_revision_ != app_->draft_revision()) {
        clear_account_edits();
        observed_draft_revision_ = app_->draft_revision();
    }
    if (!prepare_hidden && !scene_.widgets.empty() && (visuals_paused() || !IsWindowVisible(hwnd_) || IsIconic(hwnd_))) {
        if (tray_guide() && !visuals_paused() && !IsWindowVisible(hwnd_)) refresh_tutorial();
        // Controller messages and tray updates still run. Defer only the hidden
        // scene; present_window prepares its latest layout before showing it.
        update_visual_timers();
        return;
    }
    if (!ui_.overlays.empty() || ui_.tutorial_visible) compact_window_.stop_animation(hwnd_);
    if (resize_for_page()) return;
    if (offline_smoke_ && exercise_controls_ && !smoke_open_.ready) smoke_open_.fitted = motion_clock();
    if (offline_smoke_) ++smoke_scene_builds_;
    if (!theme_applied_ || app_->settings().appearance != applied_appearance_) apply_theme();
    const float w = width_dip(), h = height_dip();
    ui_.maximized = IsZoomed(hwnd_) != FALSE || (!owner_ && !ui_.anchored && w >= CompactWindow::split_width &&
        w > static_cast<float>(compact_window_.panel_width()) + 1.f);
    if (w <= 1 || h <= 1) return;
    ui_.home_reduced_motion = reduce_motion_ || palette_.high_contrast || limit_motion();
    const auto search = edits_.find("records.search");
    if (ui_.history_searching && ui_.home_focus.empty() && search != edits_.end() &&
        GetFocus() == search->second && ui_.overlays.empty() && !ui_.auto_login_prompt) {
        // Preserve a focused native edit when the header becomes scrollable.
        ui_.home_focus = "records.search";
    }
    const bool opening_search = ui_.home_focus == "records.search";
    const auto guide_focus = ui_.tutorial_visible ? ui_.home_focus : std::string{};
    if (opening_search) history_focus_pending_ = true;
    if (ui_.home_focus == "records.openSearch") restore_focus_ = ui_.home_focus;
    const auto opening_record = keyboard_cues_ && ui_.home_focus.starts_with("records.row.") ? ui_.home_focus : std::string{};
    bool same_page = false;
    if (station_motion_.selected() != ui_.detail_station && ui_.advanced_network && control_motion_allowed()) {
        // 旧组只留只读文字做淡出。按钮、操作、辅助节点随旧场景一起失效。
        std::erase_if(closing_facts_, [&](const Widget& old) { return old.anchor.back() - '0' == ui_.detail_station; });
        for (const auto& item : scene_.widgets) {
            if (item.kind != Kind::text || item.secret || !item.anchor.starts_with("station.body.")) continue;
            auto& ghost = closing_facts_.emplace_back(item);
            ghost.role = Role::none;
            ghost.id.clear();
            ghost.action = {};
            ghost.step = {};
            ghost.focusable = ghost.live = false;
        }
    }
    build_scene(scene_, canvas_, *ctx_, w, h);
    {
        fit_compact_window();
        const float next = height_dip();
        const float next_width = width_dip();
        // A detached caption uses space that used to belong to the footer.
        // Lay it out again at the fitted height before releasing capture.
        const bool detached_resize = compact_window_.dragging() && !ui_.anchored && std::abs(next - h) > .01f;
        if (detached_resize || (ui_.tutorial_visible && std::abs(next - h) > .01f) || std::abs(next_width - w) > 0.01f ||
            scene_.crosses_header_boundary(h, next)) {
            if (opening_search) ui_.home_focus = "records.search";
            if (!guide_focus.empty()) ui_.home_focus = guide_focus;
            build_scene(scene_, canvas_, *ctx_, next_width, next);
            fit_compact_window();
        }
        const auto snap = app_->snapshot();
        const CompactRevision revision{snap.epoch, app_->report_revision(), app_->system_probe_display().revision,
                                       app_->context_revision(), snap.discovery_revision, app_->wifi_revision(),
                                       snap.generation.value_or(0), app_->active_check(), snap.trust_revision};
        auto navigation = std::to_string(static_cast<int>(ui_.page)) + ":" + std::to_string(ui_.settings_tab) +
            (ui_.settings_edit_account ? ":editingAccount" : "") + ":" + std::to_string(ui_.detail_station) +
            ":" + std::to_string(ui_.proxy_assistant_client) +
            (ui_.advanced_network ? ":details" : "") + (ui_.auto_login_prompt ? ":form" : "") +
            (ui_.history_searching ? ":search" : "") + (ui_.settings_guard_expanded ? ":guard" : "") +
            (scene_.right_pane ? ":split" : "") + (ui_.tutorial_visible ? ":guide" + std::to_string(ui_.tutorial_step) : "") +
            ":" + std::to_string(ui_.history_revision) + ":" + std::to_string(app_->draft_revision()) +
            ":" + std::to_string(local_edit_revision_) +
            ":" + std::to_string(static_cast<int>(ui_.home_form_area)) + ":" + std::to_string(ui_.home_form_generation) +
            (app_->account_area_review_required() ? ":review" : "") +
            (ctx_->pending_area(snap) ? ":areaDraft" : "") +
            (ui_.show_password ? ":visible" : ":concealed") + ":" + std::to_string(app_->diagnostics_export_revision()) +
            ":" + ui_.records_feedback + (ui_.copied == "network.more" ? ":copied" :
                ui_.copied == "network.copy.failed" ? ":copyFailed" : "") +
            (ui_.update_checking ? ":checking" : "") + (ui_.update_dismissed ? ":dismissed" : "") +
            (ui_.update_available ? ":available" : "") + ":" + win::narrow(ui_.update_version) +
            (ui_.update_installing ? ":installing" : "") + (ui_.update_can_install ? ":installable" : "") +
            ":" + std::to_string(ui_.update_offer_id) +
            (ui_.overlays.empty() ? "" : ":" + ui_.overlays.back() + ":" + std::to_string(ui_.confirmation_serial));
        const bool same_targets = previous_network_selection_ == ui_.settings_network_selection &&
            previous_website_selection_ == ui_.settings_website_selection;
        if (previous_revision_ != revision) closing_facts_.clear();
        same_page = same_targets && previous_revision_ && previous_revision_->credentials == revision.credentials &&
            previous_navigation_ == navigation;
        if (!same_targets || previous_revision_ != revision || previous_navigation_ != navigation) {
            if (previous_revision_) {
                cancel_press();
                cancel_signal();
                access_->invalidate_nodes();
            }
            ++content_generation_;
            previous_revision_ = revision;
            previous_network_selection_ = ui_.settings_network_selection;
            previous_website_selection_ = ui_.settings_website_selection;
            previous_navigation_ = std::move(navigation);
        }
    }
    if (!restore_focus_.empty()) {
        if (const auto* target = scene_.find(restore_focus_); target && target->layer == scene_.top_layer() &&
            target->enabled && target->focusable) interaction_.focused = restore_focus_;
        restore_focus_.clear();
    }
    if (offline_smoke_ && exercise_controls_ && !smoke_open_.ready) smoke_open_.scene = motion_clock();
    update_popup_backdrop();
    if (offline_smoke_ && exercise_controls_ && !smoke_open_.ready) smoke_open_.backdrop = motion_clock();
    update_frame_margins();
    const Widget* focused = scene_.find(interaction_.focused);
    if (!focused || !focused->enabled || !focused->focusable || focused->layer != scene_.top_layer()) {
        interaction_.focused.clear();
        if (keyboard_cues_) {
            const auto order = scene_.focus_order();
            if (!order.empty()) interaction_.focused = order.front()->id;
        }
    }
    std::set<std::string> fields;
    for (const auto& item : scene_.widgets)
        if (item.kind == Kind::field && item.layer == scene_.top_layer()) fields.insert(item.id);
    settle_control_motion(fields != visible_edits_);
    layout_edits();
    scene_dirty_ = false;
    if (popup_.ready() && tray_transition_.opening()) {
        const auto layout = compact_window_.tray_layout(hwnd_);
        bool keep = same_page && layout && can_animate_popup();
        if (keep) {
            popup_drawing_ = true;
            keep = popup_.refresh(hwnd_, *layout, scene_, palette_, taskbar_dark_, dpi_,
                                  canvas_.text_rendering_info().text_scale, spin_, tray_transition_.progress(), &canvas_);
            popup_drawing_ = false;
        }
        if (keep) popup_generation_ = content_generation_;
        else finish_popup(ui_.anchored);
    } else if (!owner_ && ui_.anchored && !restore_attached_ && !popup_.ready() && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        if (const auto layout = compact_window_.tray_layout(hwnd_)) {
            tray_edge_ = static_cast<UINT>(layout->edge);
            tray_.set_collapse(1., tray_edge_, true);
        }
    }
    update_visual_timers();
    focus_history_search();
    if (!opening_record.empty() && IsWindowVisible(hwnd_)) set_focus(opening_record, true);
    rebuild_tooltips();
    for (auto& item : scene_.widgets) {
        if ((owner_ && (item.id == "about.update.result" || item.id == "settings.updates.status")) ||
            item.id == "records.feedback" || item.id == "network.copy.feedback" ||
            item.id == "settings.export.feedback") item.live = true;
    }
    const bool record_copy = current_record_copy(*ctx_);
    if (host_interactive()) {
        const auto announce = [&](const char* id, std::wstring* last) {
            auto* item = scene_.find(id);
            if (!item || !item->live || item->text.empty() || item->layer != scene_.top_layer()) return;
            if (last) {
                if (item->text == *last) return;
                *last = item->text;
            } else if (offline_smoke_) ++smoke_copy_announcements_;
            access_->live_region(id);
        };
        announce("status.headline", &last_headline_);
        if (copy_notice == UiState::CopyNotice::network) announce("network.copy.feedback", nullptr);
        if (record_copy) {
            if (copy_notice == UiState::CopyNotice::records) announce("records.feedback", nullptr);
        } else if (!app_->diagnostics_export_feedback().empty()) {
            auto& announced = (owner_ ? owner_ : this)->last_export_announcement_;
            const auto revision = app_->diagnostics_export_revision();
            const auto* item = scene_.find(owner_ ? "settings.export.feedback" : "records.feedback");
            if (announced != revision && item && item->live && !item->text.empty() && item->layer == scene_.top_layer()) {
                announced = revision;
                if (offline_smoke_) ++smoke_export_announcements_;
                access_->live_region(item->id);
            }
        }
        if (owner_ && !ui_.test_notice_feedback.empty())
            announce("settings.updates.testResult", &last_test_result_);
        if (ui_.update_checking) last_update_result_.clear();
        else if (owner_ && !ui_.update_background_checking)
            announce(ui_.tool == "about" ? "about.update.result" : "settings.updates.status", &last_update_result_);
    }
    access_->structure_changed();
    refresh_info();
    refresh_tutorial();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::watch_visibility() {
    if (owner_ || offline_smoke_) return;
    display_watch_ = RegisterPowerSettingNotification(hwnd_, &GUID_SESSION_DISPLAY_STATUS, DEVICE_NOTIFY_WINDOW_HANDLE);
    session_watch_ = WTSRegisterSessionNotification(hwnd_, NOTIFY_FOR_THIS_SESSION) != FALSE;
}

void MainWindow::unwatch_visibility() {
    if (session_watch_) WTSUnRegisterSessionNotification(hwnd_);
    if (display_watch_) UnregisterPowerSettingNotification(display_watch_);
    session_watch_ = false;
    display_watch_ = nullptr;
}

void MainWindow::set_visual_pause(VisualPause::Reason reason, bool active) {
    if (owner_ || offline_smoke_ || !visual_pause_.set(reason, active)) return;
    const auto refresh = [active](MainWindow& window) {
        if (!window.hwnd_ || !IsWindow(window.hwnd_)) return;
        if (active) {
            if (window.tutorial_) window.tutorial_->hide();
            if (window.owner_ && window.hiding_) window.finish_tool_exit();
            window.finish_popup(window.ui_.anchored && IsWindowVisible(window.hwnd_));
            window.cancel_signal();
            if (window.compact_window_.dragging())
                window.compact_window_.end_pull(window.hwnd_, !window.ui_.anchored);
            if (window.ui_.show_password) {
                window.ui_.show_password = false;
                const auto password = window.edits_.find("account.password");
                if (password != window.edits_.end()) SendMessageW(password->second, EM_SETPASSWORDCHAR, 0x25CF, 0);
            }
            window.pending_activations_.clear();
            window.cancel_press();
            if (window.access_) window.access_->invalidate_nodes();
            window.stop_visual_timers();
            window.compact_window_.stop_animation(window.hwnd_);
        } else {
            window.rebuild();
        }
    };
    refresh(*this);
    for (auto& [name, tool] : tools_) if (tool) refresh(*tool);
    if (active) tray_.suspend_motion();
    else update_tray();
}

void MainWindow::stop_visual_timers() {
    if (history_deadline_) {
        KillTimer(hwnd_, kTimerHistory);
        history_deadline_.reset();
    }
    occlusion_stopped_signal_ = false;
    stop_control_motion();
    stop_signal_timer();
    canvas_.update_motion(scene_, false, true);
    if (spin_timer_armed_) KillTimer(hwnd_, kTimerSpin);
    if (clock_timer_armed_) KillTimer(hwnd_, kTimerUiClock);
    if (paint_retry_ms_) KillTimer(hwnd_, kTimerPaintRetry);
    paint_retry_ms_ = 0;
    spin_timer_armed_ = clock_timer_armed_ = false;
    spin_damage_ = {};
    spin_ = 0;
}

bool MainWindow::start_popup_clock() {
    if (offline_smoke_ && !exercise_controls_) return SetTimer(hwnd_, TrayPopup::timer, motion::frame_interval_ms, nullptr) != 0;
    return compact_window_.start_track(hwnd_, CompactWindow::Track::popup);
}

void MainWindow::stop_popup_clock() {
    if (offline_smoke_ && !exercise_controls_) KillTimer(hwnd_, TrayPopup::timer);
    else compact_window_.stop_track(CompactWindow::Track::popup);
}

bool MainWindow::control_motion_allowed() const {
    return (!offline_smoke_ || exercise_controls_) && !visuals_paused() && !reduce_motion_ && !palette_.high_contrast &&
           !limit_motion() && !tray_transition_.live();
}

bool MainWindow::sample_sheet(Scene& scene, double now, bool animate) {
    const auto sheet = scene.top_layer() > 0 && !ui_.overlays.empty() ?
        ui_.overlays.back() + std::to_string(ui_.confirmation_serial) : std::string{};
    if (sheet != control_sheet_) {
        control_sheet_ = sheet;
        sheet_since_ = now;
    }
    if (sheet_exit_) {
        const double left = sheet_exit_->until - now;
        if (animate && left > 0 && sheet.empty() && sheet_exit_->tab == ui_.settings_tab && !ui_.tutorial_visible) {
            auto& image = sheet_exit_->image;
            image.dialog_in = static_cast<float>(eased(Ease::out, left / design::time::dialog));
            image.smoke_in = static_cast<float>(std::min(1., left / design::time::fast));
            scene.dialog_in = scene.smoke_in = 1;
            sheet_since_ = -1;
            return true;
        }
        sheet_exit_.reset();
    }
    if (!animate || sheet.empty() || sheet_since_ < 0 || now - sheet_since_ >= design::time::dialog) {
        sheet_elapsed_ = design::time::dialog;
        sheet_since_ = -1;
        scene.dialog_in = scene.smoke_in = 1;
        return false;
    }
    const double elapsed = sheet_elapsed_ = std::max(0., now - sheet_since_);
    scene.dialog_in = static_cast<float>(eased(Ease::out, elapsed / design::time::dialog));
    scene.smoke_in = static_cast<float>(std::min(1., elapsed / design::time::fast));
    return true;
}

// 每次绘制前算一遍：悬停、按下、选中、滑动、换页和刷新箭头都从这里取数值。
// 有动画在走就让帧时钟继续，走完就停，空闲时不占用处理器。
void MainWindow::update_looks(Scene& scene, const Interaction& shown) {
    const bool animate = control_motion_allowed();
    control_motion_.begin(motion_clock(), animate);
    const auto* menu = animate && detach_menu_.moving(control_motion_.now()) ? scene.find("compact.more") : nullptr;
    const bool dropping = menu && scene.find("compact.close");
    const float drop = dropping ? static_cast<float>(detach_menu_.at(control_motion_.now())) : 1.f;
    if (dropping) control_motion_.keep();
    else detach_menu_ = {};
    if (station_motion_.sample(control_motion_.now(), scene.layers.front().scroll, animate)) control_motion_.keep();
    else closing_facts_.clear();
    const int top = scene.top_layer();
    bool arrow = false;
    for (auto& w : scene.widgets) {
        WidgetLook look;
        const bool hot = w.enabled && w.layer == top && !w.id.empty() && w.id == shown.hovered;
        const bool station_name = w.id.starts_with("home.station.");
        const bool selectable = w.kind == Kind::toggle || w.kind == Kind::radio || w.control == CompactControl::tab ||
            w.control == CompactControl::list_row || w.tone == "disclosureChevron" ||
            (w.control == CompactControl::row_button && w.tone == "down");
        if (w.kind == Kind::field && w.compact && !w.id.empty())
            control_motion_.field(w.id, w.enabled && w.layer == top && w.id == shown.focused, look);
        else if (w.control != CompactControl::none && !w.id.empty())
            control_motion_.feel(w.id, hot, hot && w.id == shown.pressed,
                                 station_name ? double(w.color == "textPrimary") : selectable ? double(w.checked) : -1., look,
                                 w.control == CompactControl::checkbox, w.kind == Kind::toggle);
        if (w.anchor.starts_with("station.")) station_motion_.follow(w.anchor, w.rect.bottom, look, w.tone == "stationChevron");
        else control_motion_.follow(w.anchor, look, w.control == CompactControl::card);
        if (w.layer == 0 && w.scrolls) control_motion_.page(look);
        if (w.control == CompactControl::pill) {
            float left = 0, right = 0;
            control_motion_.pill(w.rect.left, w.rect.right - w.rect.left, left, right);
            look.dx = left - w.rect.left;
            look.grow = (right - left) - (w.rect.right - w.rect.left);
        }
        if (w.id == "home.refresh" || w.id == "home.cancel") {
            look.turn = control_motion_.spin(w.kind == Kind::spinner);
            arrow = true;
        }
        if (dropping) {
            if (w.id == "compact.more" || w.group == "moreBadge")
                look.dy += (design::size::more_top - menu->rect.top) * (1.f - drop);
            else if (w.group == "caption")
                look.alpha *= std::clamp((drop - .54f) / .46f, 0.f, 1.f);
        }
        w.look = look;
    }
    if (!arrow) control_motion_.stop_spin();
    if (sample_sheet(scene, control_motion_.now(), animate)) control_motion_.keep();
    if (animate && scroll_.moving(control_motion_.now())) control_motion_.keep();
    const bool more = control_motion_.end();
    const auto track = CompactWindow::Track::controls;
    if (more && !compact_window_.tracking(track)) {
        if (!compact_window_.start_track(hwnd_, track)) {        // 帧时钟起不来就直接到位，不留半截
            control_motion_.reset();
            detach_menu_ = {};
            station_motion_ = {};
            closing_facts_.clear();
            sample_sheet(scene, control_motion_.now(), false);
            for (auto& w : scene.widgets) w.look = {};
        }
    } else if (!more && compact_window_.tracking(track)) compact_window_.stop_track(track);
    if (!sheet_exit_ && edits_waiting_ && scene.dialog_in >= 1 && !control_motion_.turning() && !compact_window_.revealing_tool())
        PostMessageW(hwnd_, CompactWindow::edits_message, 0, 0);
}

// 按布局准备过渡文字，动画帧只绘制。被对话框遮住的编辑框已清空，密码只取掩码长度。
void MainWindow::prepare_field_previews() {
    const int top = scene_.top_layer();
    scene_.paint_fields = edits_waiting_ || top > 0;
    std::wstring account;
    int dots = -1;
    for (auto& w : scene_.widgets) {
        if (w.kind != Kind::field) continue;
        w.text.clear();
        if (w.layer == top && !edits_waiting_) continue;
        if (w.id == "account.account" || w.id == "account.password") {
            const bool secret = w.id == "account.password";
            w.detail = win::widen(copy::text(secret ? "account.passwordLabel" : "dashboard.accountPlaceholder"));
            if (w.layer == top) {
                const auto edit = edits_.find(w.id);
                if (edit == edits_.end()) continue;
                if (secret) w.text.assign(std::clamp(GetWindowTextLengthW(edit->second), 0, 40), L'\u25CF');
                else w.text = window_text(edit->second);
            } else {
                if (dots < 0) {
                    auto draft = app_->draft();
                    dots = draft.password.empty() ? 0 : MultiByteToWideChar(CP_UTF8, 0, draft.password.data(),
                                               static_cast<int>(draft.password.size()), nullptr, 0);
                    win::wipe(draft.password);
                    account = win::widen(draft.account);
                }
                if (secret) w.text.assign(std::clamp(dots, 0, 40), L'\u25CF');
                else w.text = account;
            }
        } else if (w.id == "internet.url") {
            w.text = ui_.internet_url;
            w.detail = win::widen(copy::text("internet.addPlaceholder"));
        } else if (w.id == "memory.name") {
            w.text = ui_.network_name_draft;
            w.detail = win::widen(copy::text(!ui_.overlays.empty() && ui_.overlays.back() == "wifiName" ?
                        "wifiRecovery.windows.manualSSID.placeholder" : "memory.namePlaceholder"));
        } else if (w.id == "help.search") w.text = ui_.help_search;
        else if (w.id == "records.search") w.text = ui_.search;
    }
}

void MainWindow::stop_control_motion() {
    if (compact_window_.tracking(CompactWindow::Track::controls)) compact_window_.stop_track(CompactWindow::Track::controls);
    control_motion_.reset();
    detach_menu_ = {};
    sample_sheet(scene_, 0, false);
    station_motion_ = {};
    closing_facts_.clear();
    scroll_ = {};
    for (auto& w : scene_.widgets) w.look = {};
}

// 页面重建后：同一页里的行从旧位置滑到新位置，新出现的行淡入；换了选项卡就整页从那一侧滑进来。
void MainWindow::settle_control_motion(bool fields_changed) {
    // 面板贴着托盘往上长，行的位置跟着窗口走，这时不再另外滑动；工具窗左上角不动，边长高边换页互不影响
    const bool animate = control_motion_allowed() && IsWindowVisible(hwnd_) && (owner_ || !compact_window_.resizing());
    const auto now = motion_clock();
    sample_sheet(scene_, now, animate);
    const auto view = std::to_string(static_cast<int>(ui_.page)) + ":" + ui_.tool + ":" + std::to_string(ui_.settings_tab) + ":" +
        (ui_.overlays.empty() ? "" : ui_.overlays.back()) + (ui_.anchored ? ":tray" : ":window") +
        (scene_.right_pane ? ":split" : "") + (ui_.advanced_network ? ":details" : "");
    const bool same = view == control_view_;
    if (!same && ui_.page == Page::settings && ui_.overlays.empty() && control_tab_ >= 0 && control_tab_ != ui_.settings_tab) {
        control_motion_.turn_page(now, ui_.settings_tab > control_tab_ ? 1 : -1, animate, control_tab_, ui_.settings_tab);
    }
    if (!same) scroll_ = {};
    control_tab_ = ui_.page == Page::settings ? ui_.settings_tab : -1;
    control_view_ = view;
    std::map<std::string, std::pair<float, float>> spots;
    StationMotion::Tops tops{};
    unsigned rows = 0;
    for (const auto& w : scene_.widgets) {
        if (w.anchor.empty()) continue;
        if (w.anchor.starts_with("station.")) {
            if (w.anchor.starts_with("station.row.")) {
                const auto i = static_cast<std::size_t>(w.anchor.back() - '0');
                if (i < tops.size() && !(rows & (1u << i))) {
                    tops[i] = w.rect.top;
                    rows |= 1u << i;
                }
            }
            continue;
        }
        auto [it, fresh] = spots.try_emplace(w.anchor, w.rect.top, w.rect.bottom);
        if (!fresh) it->second = {std::min(it->second.first, w.rect.top), std::max(it->second.second, w.rect.bottom)};
    }
    for (const auto& [key, spot] : spots) control_motion_.place(key, spot.first, spot.second);
    // 系统 EDIT 与底框必须同时就位。原生编辑行改位时仍用原有的直接布局。
    const bool edit_moved = !fields_changed && !visible_edits_.empty() &&
        std::any_of(scene_.widgets.begin(), scene_.widgets.end(), [&](const Widget& w) {
            return w.kind == Kind::field && control_motion_.relocated(w.anchor);
        });
    control_motion_.settle(now, animate && !fields_changed && !edit_moved, same);
    // 重建和首次 WM_PAINT 之间也可能收到鼠标或辅助调用，先同步初始可见范围。
    for (auto& w : scene_.widgets) {
        if (w.anchor.starts_with("station.")) continue;
        control_motion_.follow(w.anchor, w.look, w.control == CompactControl::card);
        if (w.layer == 0 && w.scrolls) control_motion_.page(w.look);
    }
    if (rows == 15 && ui_.overlays.empty()) {
        const bool transition = same && !fields_changed && control_motion_allowed() && IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
        if (station_motion_.selected() != ui_.detail_station) scroll_ = {};
        for (auto& old : closing_facts_) {
            const auto i = static_cast<std::size_t>(old.anchor.back() - '0');
            const float dy = tops[i] - station_motion_.tops()[i];
            old.rect.top += dy;
            old.rect.bottom += dy;
        }
        station_motion_.layout(tops, ui_.detail_station, scene_.layers.front().scroll, now, transition);
        for (auto& w : scene_.widgets)
            station_motion_.follow(w.anchor, w.rect.bottom, w.look, w.tone == "stationChevron");
    } else station_motion_ = {};
    if (!station_motion_.moving()) closing_facts_.clear();
    else scene_.widgets.reserve(scene_.widgets.size() + closing_facts_.size());
}

void MainWindow::update_signal_timer() {
    const bool visible = (!offline_smoke_ || (exercise_controls_ && ui_.advanced_network)) &&
                         !visuals_paused() && !tray_transition_.live() &&
                         IsWindowVisible(hwnd_) && !IsIconic(hwnd_);
    const auto interval = canvas_.update_motion(scene_, visible, reduce_motion_ || palette_.high_contrast);
    if (!interval) stop_signal_timer();
    else if (!signal_timer_armed_) {
        if (++signal_timer_ > 0xefff) signal_timer_ = 0x6000;
        signal_timer_armed_ = compact_window_.start_track(hwnd_, CompactWindow::Track::signal);
        if (!signal_timer_armed_) {
            canvas_.update_motion(scene_, false, true);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

namespace {
D2D1_RECT_F visible_part(const Scene& scene, const Widget& item) {
    if (item.layer != scene.top_layer()) return {};
    auto r = scene.visible_rect(item);
    if (item.scrolls) {
        const auto v = scene.viewport(item);
        r.left = std::max(r.left, v.left);
        r.top = std::max(r.top, v.top);
        r.right = std::min(r.right, v.right);
        r.bottom = std::min(r.bottom, v.bottom);
    }
    return r.right > r.left && r.bottom > r.top ? r : D2D1_RECT_F{};
}
}

RECT MainWindow::spinner_bounds() const {
    RECT client{}, dirty{};
    GetClientRect(hwnd_, &client);
    const auto scale = host_scale();
    for (const auto& w : scene_.widgets) {
        if (w.kind != Kind::spinner) continue;
        const auto r = visible_part(scene_, w);
        if (r.right <= r.left || r.bottom <= r.top) continue;
        const RECT icon{static_cast<LONG>(std::floor(r.left * scale)) - 2, static_cast<LONG>(std::floor(r.top * scale)) - 2,
                        static_cast<LONG>(std::ceil(r.right * scale)) + 2, static_cast<LONG>(std::ceil(r.bottom * scale)) + 2};
        UnionRect(&dirty, &dirty, &icon);
    }
    IntersectRect(&dirty, &dirty, &client);
    return dirty;
}

bool MainWindow::shows_countdown() const {
    for (const auto id : {"network.environment.authorization", "guard.cooldown"}) {
        const auto* w = scene_.find(id);
        if (!w) continue;
        const auto r = visible_part(scene_, *w);
        if (r.bottom > r.top && r.top < height_dip() && r.bottom > 0) return true;
    }
    return false;
}

void MainWindow::update_visual_timers() {
    if (!app_) return;
    if (tray_transition_.live() || visuals_paused() || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) return stop_visual_timers();
    const auto snap = app_->snapshot();
    if (snap.sleeping) return stop_visual_timers();
    update_signal_timer();
    const bool reduced = reduce_motion_ || palette_.high_contrast || limit_motion();
    spin_damage_ = (snap.busy || app_->system_connectivity_running()) && !reduced ? spinner_bounds() : RECT{};
    const bool spin = !IsRectEmpty(&spin_damage_) && !control_motion_allowed();   // 能用帧时钟就不用 50 毫秒的定时器
    if (spin && !spin_timer_armed_) spin_timer_armed_ = SetTimer(hwnd_, kTimerSpin, 50, nullptr) != 0;
    if (!spin && spin_timer_armed_) {
        KillTimer(hwnd_, kTimerSpin);
        spin_timer_armed_ = false;
        spin_ = 0;
    }
    if (ui_.was_showing_history && !offline_smoke_ && !owner_ && ui_.overlays.empty()) {
        const auto now = AppController::wall_now();
        const auto due = next_history_change(ui_, now);
        if (due && due != history_deadline_) {
            const auto interval = static_cast<UINT>(std::clamp(std::ceil((*due - now) * 1000), 30., 90000000.));
            if (SetTimer(hwnd_, kTimerHistory, interval, nullptr)) history_deadline_ = due;
        }
    } else if (history_deadline_) {
        KillTimer(hwnd_, kTimerHistory);
        history_deadline_.reset();
    }
    if (snap.cooldown_remaining && shows_countdown()) {
        if (!clock_timer_armed_) clock_timer_armed_ = SetTimer(hwnd_, kTimerUiClock, 1000, nullptr) != 0;
    } else if (clock_timer_armed_) {
        KillTimer(hwnd_, kTimerUiClock);
        clock_timer_armed_ = false;
    }
}

// ---------------- native text fields ----------------
HWND MainWindow::ensure_edit(const std::string& id, bool secret) {
    const auto found = edits_.find(id);
    HWND edit = found == edits_.end() ? nullptr : found->second;
    const Widget* field = scene_.find(id);
    const std::wstring label = field ? field->name : L"";
    const std::string role = id == "memory.name" && !ui_.overlays.empty() ? ui_.overlays.back() : "";
    if (edit && edit_labels_[id] == label && (id != "memory.name" || network_edit_role_ == role)) return edit;
    if (!edit) {
        DWORD style = WS_CHILD | WS_TABSTOP | ES_AUTOHSCROLL;
        if (secret || id == "account.password") style |= ES_PASSWORD;
        // GDI's EDIT draws zero-alpha text and caret pixels. Keep its native
        // surface opaque even when the parent uses premultiplied glass.
        edit = CreateWindowExW(WS_EX_LAYERED, L"EDIT", L"", style, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
        if (edit && !SetLayeredWindowAttributes(edit, 0, 255, LWA_ALPHA)) {
            DestroyWindow(edit);
            edit = nullptr;
        }
        if (!edit) {
            native_edit_fallback_ = true;
            edit = CreateWindowExW(0, L"EDIT", L"", style, 0, 0, 10, 10, hwnd_, nullptr, instance_, nullptr);
            update_popup_backdrop();
        }
        if (!edit) return nullptr;
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
        const WPARAM limit = id == "account.password" ? 1024 : id == "account.account" ? 256 :
            id == "memory.name" ? 160 : id == "help.search" || id == "records.search" ? 100 : 2048;
        SendMessageW(edit, EM_SETLIMITTEXT, limit, 0);
        SetWindowSubclass(edit, &MainWindow::edit_proc, 1, reinterpret_cast<DWORD_PTR>(this));
        edits_[id] = edit;
    }
    edit_labels_[id] = label;
    if (id == "memory.name") {
        network_edit_role_ = role;
        visible_edits_.erase(id);
    }
    if (id == "internet.url" || id == "records.search" || id == "help.search") {
        const auto cue = T(id == "internet.url" ? "internet.addPlaceholder" :
                           id == "help.search" ? "help.search" : "compact.history.searchHint");
        SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    } else if (id == "account.account" || id == "account.password") {
        const auto cue = win::widen(copy::text(id == "account.account" ? "dashboard.accountPlaceholder" : "account.passwordLabel"));
        SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    } else if (id == "memory.name") {
        const auto cue = win::widen(copy::text(!ui_.overlays.empty() && ui_.overlays.back() == "wifiName" ?
            "wifiRecovery.windows.manualSSID.placeholder" : "memory.namePlaceholder"));
        SendMessageW(edit, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(cue.c_str()));
    }
    // Accessible name for the native control (dynamic annotation).
    if (field) {
        Microsoft::WRL::ComPtr<IAccPropServices> props;
        if (SUCCEEDED(CoCreateInstance(CLSID_AccPropServices, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(props.GetAddressOf()))))
            props->SetHwndPropStr(edit, static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, field->name.c_str());
    }
    return edit;
}

std::string MainWindow::edit_id(HWND edit) const {
    for (const auto& [id, handle] : edits_)
        if (handle == edit) return id;
    return {};
}

void MainWindow::load_edit_text(const std::string& id, HWND edit) {
    std::wstring text;
    if (id == "account.account" || id == "account.password") {
        auto draft = app_->draft();
        text = win::widen(id == "account.account" ? draft.account : draft.password);
        win::wipe(draft.password);
    } else if (id == "internet.url") {
        text = ui_.internet_url;
    } else if (id == "memory.name") {
        text = ui_.network_name_draft;
    } else if (id == "records.search") {
        text = ui_.search;
    } else if (id == "help.search") {
        text = ui_.help_search;
    }
    SetWindowTextW(edit, text.c_str());
    win::wipe(text);
}

void MainWindow::clear_edit(const std::string& id) {
    const auto edit = edits_.find(id);
    if (edit == edits_.end()) return;
    const bool was_syncing = std::exchange(syncing_edits_, true);
    if (id == "account.password") SendMessageW(edit->second, EM_SETPASSWORDCHAR, 0x25CF, 0);
    SetWindowTextW(edit->second, L"");
    SendMessageW(edit->second, EM_EMPTYUNDOBUFFER, 0, 0);
    syncing_edits_ = was_syncing;
}

void MainWindow::clear_account_edits() {
    ui_.show_password = false;
    ui_.reload_account_inputs = true;
    for (auto& item : scene_.widgets)
        if (item.kind == Kind::field && (item.id == "account.account" || item.id == "account.password"))
            win::wipe(item.text);
    clear_edit("account.account");
    clear_edit("account.password");
}

void MainWindow::finish_tool_reveal() {
    if (!compact_window_.revealing_tool()) return;
    compact_window_.finish_reveal(hwnd_);
    // 等待下一次 WM_PAINT 会漏掉请求焦点或键盘输入的第一条消息。
    if (edits_waiting_ && !syncing_edits_) layout_edits();
}

void MainWindow::layout_edits() {
    if (owner_ && hiding_) return;
    syncing_edits_ = true;
    edits_waiting_ = false;
    const float s = dpi_ / 96.0f;
    const int top = scene_.top_layer();
    const bool reload_account = ui_.reload_account_inputs;
    std::set<std::string> present;
    for (const Widget& w : scene_.widgets) {
        if (w.kind != Kind::field || w.layer != top) continue;
        present.insert(w.id);
        HWND edit = ensure_edit(w.id, w.secret);
        if (!edit) {
            present.erase(w.id);
            continue;
        }
        if (!visible_edits_.count(w.id) || (reload_account && (w.id == "account.account" || w.id == "account.password"))) load_edit_text(w.id, edit);
        if (w.id == "internet.url" && ui_.clear_internet_input) {
            SetWindowTextW(edit, L""); ui_.clear_internet_input = false;
        }
        const D2D1_RECT_F r = scene_.visible_rect(w);
        const auto viewport = scene_.viewport(w);
        const bool waiting = (sheet_exit_ || control_motion_.turning() || compact_window_.revealing_tool() ||
                              (top > 0 && scene_.dialog_in < 1)) && GetFocus() != edit;
        edits_waiting_ |= waiting;
        const bool visible = !waiting && (!w.scrolls || (r.top >= viewport.top && r.bottom <= viewport.bottom));
        const bool password = w.id == "account.password";
        if (password && !visible && ui_.show_password) {
            ui_.show_password = false;
            std::erase(pending_activations_, "account.show");
            if (access_) access_->invalidate_nodes();
            PostMessageW(hwnd_, kRemaskPassword, presentation_, 0);
        }
        const WPARAM mask = (w.secret || (password && !ui_.show_password)) ? 0x25CF : 0;
        if (static_cast<WPARAM>(SendMessageW(edit, EM_GETPASSWORDCHAR, 0, 0)) != mask) {
            SendMessageW(edit, EM_SETPASSWORDCHAR, mask, 0);
            InvalidateRect(edit, nullptr, TRUE);
        }
        const float line = canvas_.line_height(TextStyle::body);
        const bool enabled = w.enabled && (!app_->read_only() || w.id == "records.search" || w.id == "help.search");
        if ((!visible || !enabled) && GetFocus() == edit) SetFocus(hwnd_);
        EnableWindow(edit, enabled);
        const float inset = w.compact ? design::size::field_pad : 12.f;
        const float padding = inset + scene_.field_right_inset(w);
        SetWindowPos(edit, HWND_TOP, static_cast<int>((r.left + inset) * s), static_cast<int>((r.top + (r.bottom - r.top - line) / 2) * s),
                     static_cast<int>(std::max(1.f, (r.right - r.left - padding) * s)), static_cast<int>(line * s),
                     SWP_NOACTIVATE | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }
    for (const auto& [id, edit] : edits_) {
        if (present.count(id)) continue;
        if (GetFocus() == edit) SetFocus(hwnd_);
        ShowWindow(edit, SW_HIDE);
        if (visible_edits_.count(id)) clear_edit(id);
    }
    visible_edits_ = std::move(present);
    prepare_field_previews();
    if (!visible_edits_.empty() && !compact_window_.revealing_tool()) compact_window_.finish_reveal(hwnd_);
    ui_.reload_account_inputs = false;
    syncing_edits_ = false;
    if (ui_.tutorial_visible && !scene_dirty_) refresh_tutorial(true);
}

void MainWindow::on_edit_changed(HWND edit) {
    if (syncing_edits_ || !host_interactive() || !IsWindowVisible(edit)) return;
    const std::string id = edit_id(edit);
    if (id == "account.account" || id == "account.password") {
        if (observed_draft_revision_ != app_->draft_revision()) {
            request_rebuild();
            return;
        }
        const auto account_edit = edits_.find("account.account");
        const auto password_edit = edits_.find("account.password");
        const std::wstring account = account_edit != edits_.end() ? window_text(account_edit->second) : L"";
        std::wstring password = password_edit != edits_.end() ? window_text(password_edit->second) : L"";
        std::string password_utf8 = win::narrow(password);
        app_->set_draft(win::narrow(account), password_utf8);
        observed_draft_revision_ = app_->draft_revision();
        win::wipe(password);
        win::wipe(password_utf8);
        ui_.account_feedback.clear();
    } else if (id == "internet.url") {
        ++local_edit_revision_;
        ui_.internet_url = window_text(edit);
        ui_.internet_error.clear();
    } else if (id == "memory.name") {
        ++local_edit_revision_;
        ui_.network_name_draft = window_text(edit);
        ui_.network_name_error.clear();
    } else if (id == "records.search") {
        auto query = window_text(edit);
        if (query != ui_.search && scene_.compact_history_bar.height > 0) {
            if (!scroll_right_) scroll_ = {};
            scene_.layers.front().scroll = 0;
        }
        ui_.edit_history_search(std::move(query), scene_.layers.front());
    } else if (id == "help.search") {
        ui_.help_search = window_text(edit);
        ui_.collapsed_help_matches.clear();
        scene_.layers[0].scroll = 0;
    }
    request_rebuild();
}

LRESULT CALLBACK MainWindow::edit_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR ref) {
    auto* self = reinterpret_cast<MainWindow*>(ref);
    if (message == WM_IME_ENDCOMPOSITION || message == WM_KILLFOCUS) self->composing_ = false;
    if (self->space_focus_edit_ == edit) {
        if (message == WM_KILLFOCUS || message == WM_NCDESTROY || (message == WM_KEYUP && wparam == VK_SPACE) ||
            (message == WM_KEYDOWN && wparam == VK_SPACE && !(lparam & (1LL << 30))))
            self->space_focus_edit_ = nullptr;
        else if ((message == WM_KEYDOWN || message == WM_CHAR) && wparam == VK_SPACE && (lparam & (1LL << 30)))
            return 0;
    }
    if (!self->syncing_edits_ && (!self->host_interactive() || !IsWindowVisible(edit)) &&
        (message == WM_SETTEXT || message == EM_REPLACESEL || message == WM_PASTE || message == WM_CUT ||
         message == WM_CLEAR || message == WM_UNDO || message == EM_UNDO || message == WM_CHAR ||
         message == WM_KEYDOWN || message == WM_SETFOCUS || message == WM_IME_STARTCOMPOSITION ||
         message == WM_IME_CHAR || message == WM_IME_COMPOSITION || message == WM_SYSCHAR)) return 0;
    if (message == WM_IME_STARTCOMPOSITION) self->composing_ = true;
    if (message == WM_IME_STARTCOMPOSITION || message == WM_IME_ENDCOMPOSITION) InvalidateRect(edit, nullptr, FALSE);
    if (message == WM_PAINT && !self->palette_.high_contrast && !self->composing_ &&
        self->edit_font_ && IsWindowEnabled(edit) && !GetWindowTextLengthW(edit)) {
        wchar_t cue[256]{};
        if (SendMessageW(edit, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(cue), 256) && cue[0]) {
            PAINTSTRUCT ps{};
            HDC dc = BeginPaint(edit, &ps);
            if (dc) {
                RECT box{};
                GetClientRect(edit, &box);
                // GDI glyphs can clear alpha on glass. Composite the empty hint on its field first.
                BITMAPINFO info{};
                info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                info.bmiHeader.biWidth = box.right;
                info.bmiHeader.biHeight = -box.bottom;
                info.bmiHeader.biPlanes = 1;
                info.bmiHeader.biBitCount = 32;
                void* pixels = nullptr;
                HDC scratch = CreateCompatibleDC(dc);
                HBITMAP image = scratch ? CreateDIBSection(dc, &info, DIB_RGB_COLORS, &pixels, nullptr, 0) : nullptr;
                auto saved = image ? SelectObject(scratch, image) : nullptr;
                HDC paint = saved ? scratch : dc;
                const auto brush = reinterpret_cast<HBRUSH>(SendMessageW(self->hwnd_, WM_CTLCOLOREDIT,
                    reinterpret_cast<WPARAM>(paint), reinterpret_cast<LPARAM>(edit)));
                FillRect(paint, &box, brush);
                auto font = SelectObject(paint, self->edit_font_);
                const auto& colors = self->palette_.dark ? design::kDark : design::kLight;
                const auto background = GetBkColor(paint);
                const auto face = (unsigned(GetRValue(background)) << 24) | (unsigned(GetGValue(background)) << 16) |
                                  (unsigned(GetBValue(background)) << 8) | 255u;
                const auto ink = self->canvas_.has_backdrop() ? self->palette_.glass_secondary : colors.text2;
                const auto cue_color = design::blend(face, ink | 0xffu, (ink & 255u) / 255.);
                SetTextColor(paint, RGB(cue_color >> 24, cue_color >> 16, cue_color >> 8));
                SetBkMode(paint, TRANSPARENT);
                DrawTextW(paint, cue, -1, &box, DT_LEFT | DT_NOPREFIX | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
                SelectObject(paint, font);
                if (saved) {
                    GdiFlush();
                    auto* argb = static_cast<DWORD*>(pixels);
                    const auto count = static_cast<size_t>(box.right) * box.bottom;
                    for (size_t i = 0; i < count; ++i) argb[i] |= 0xff000000u;
                    BitBlt(dc, 0, 0, box.right, box.bottom, paint, 0, 0, SRCCOPY);
                    SelectObject(scratch, saved);
                }
                if (image) DeleteObject(image);
                if (scratch) DeleteDC(scratch);
            }
            EndPaint(edit, &ps);
            return 0;
        }
    }
    if (message == WM_KEYDOWN && (self->composing_ || wparam == VK_PROCESSKEY))
        return DefSubclassProc(edit, message, wparam, lparam);
    if (message == WM_KEYDOWN) {
        const bool command = wparam == VK_RETURN || wparam == VK_ESCAPE || wparam == VK_F5 || compact_shortcut(wparam);
        if (command && (lparam & (1LL << 30))) return 0;
        if ((command || wparam == VK_TAB) && (self->signal_down_ || !self->interaction_.pressed.empty())) {
            self->on_key(wparam);
            return 0;
        }
    }
    switch (message) {
        case WM_LBUTTONDOWN:
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
            self->dismiss_info();
            break;
        case WM_KEYDOWN:
            if (wparam == VK_RETURN) {
                const std::string id = self->edit_id(edit);
                if (id == "memory.name") self->activate("memory.nameSave", true);
                else if (id == "internet.url") self->activate("internet.add", true);
                else if (id == "account.account") self->set_focus("account.password", true);
                else if (id == "account.password") {
                    for (auto target : {"account.save", "account.enable", "account.loginOnce"}) {
                        const auto* button = self->scene_.find(target);
                        if (!button || !button->enabled || !button->focusable ||
                            button->layer != self->scene_.top_layer()) continue;
                        self->set_focus(target, true);
                        break;
                    }
                }
                else if (id == "account.account" || id == "account.password") self->activate("account.save", true);
                return 0;
            }
            if (wparam == VK_TAB || wparam == VK_ESCAPE || wparam == VK_F5 || wparam == VK_F6 || compact_shortcut(wparam)) {
                self->keyboard_cues_ = true;
                self->on_key(wparam);
                return 0;
            }
            break;
        case WM_CHAR:
            if (wparam == L'\t' || wparam == L'\r' || wparam == 27) return 0;  // suppress the default beep
            if (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0 &&
                (wparam == 6 || wparam == 12 || wparam == 17 || wparam == 18 || wparam == 23 ||
                 wparam == 25 || wparam == ',' || (wparam >= '1' && wparam <= '3'))) return 0;
            break;
        case WM_SETFOCUS:
            self->interaction_.focused = self->edit_id(edit);
            [[fallthrough]];
        case WM_KILLFOCUS:
            InvalidateRect(edit, nullptr, TRUE);
            InvalidateRect(self->hwnd_, nullptr, FALSE);
            break;
        case WM_NCDESTROY:
            RemoveWindowSubclass(edit, &MainWindow::edit_proc, 1);
            break;
        default: break;
    }
    return DefSubclassProc(edit, message, wparam, lparam);
}

// ---------------- theme ----------------
void MainWindow::apply_theme() {
    // Fake appearance applies solely to the isolated visual fixtures; no system setting is written.
    win::SystemAppearance sys = offline_smoke_ ? win::SystemAppearance{} : win::read_appearance();
    if (offline_smoke_) { sys.apps_dark = false; sys.text_scale = 1; }
    const Appearance preference = app_ ? app_->settings().appearance : Appearance::system;
    const bool dark = preference == Appearance::system ? sys.apps_dark : preference == Appearance::dark;
    palette_ = make_palette(dark, sys.high_contrast);
    applied_appearance_ = preference;
    theme_applied_ = true;
    ++content_generation_;
    reduce_motion_ = sys.reduce_motion;
    refresh_transparency();
    taskbar_dark_ = sys.taskbar_dark;
    canvas_.set_text_scale(sys.text_scale);
    if (!owner_) compact_window_.set_text_scale(sys.text_scale);
    set_menu_style({palette_.dark, palette_.high_contrast, transparency_allowed_, !reduce_motion_, sys.text_scale});
    canvas_.refresh_text_rendering();
    apply_window_frame(hwnd_, palette_);
    HFONT previous = edit_font_;
    const int height = -static_cast<int>(tokens::kFontBodySize * sys.text_scale * dpi_ / 96.0f + 0.5f);
    const auto edit_family = canvas_.text_rendering_info().font_family;
    edit_font_ = CreateFontW(height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             native_edit_font_quality(), DEFAULT_PITCH | FF_DONTCARE, edit_family.c_str());
    for (const auto& [id, edit] : edits_) {
        SendMessageW(edit, WM_SETFONT, reinterpret_cast<WPARAM>(edit_font_), TRUE);
        InvalidateRect(edit, nullptr, TRUE);
    }
    if (previous) DeleteObject(previous);
}

// ---------------- interaction ----------------
std::string MainWindow::host_focus() const {
    GUITHREADINFO info{};
    info.cbSize = sizeof info;
    if (!host_interactive() || !GetGUIThreadInfo(0, &info) || !info.hwndFocus) return {};
    if (info.hwndFocus != hwnd_) return IsChild(hwnd_, info.hwndFocus) ? edit_id(info.hwndFocus) : std::string{};
    const auto* w = scene_.find(interaction_.focused);
    return w && w->kind != Kind::field ? w->id : std::string{};
}

void MainWindow::host_activate(const std::string& id) {
    if (!host_interactive()) return;
    finish_tool_reveal();
    if (popup_.ready() && tray_transition_.opening()) finish_popup(true);
    pending_activations_.push_back(id);
    PostMessageW(hwnd_, kMsgActivateWidget, presentation_, 0);
}

bool MainWindow::action_target_ready(const Widget& item) {
    if (!item.enabled || !item.focusable || item.layer != scene_.top_layer()) return false;
    if (item.layer > 0 && scene_.sheet_opacity() < .8f) return false;
    if (!item.look.readable(item.rect.bottom)) return false;
    const auto client = D2D1::RectF(0, 0, width_dip(), height_dip());
    const auto visible = [&](const Widget& w) {
        auto bounds = scene_.visible_rect(w);
        bounds.left += w.look.dx;
        bounds.right += w.look.dx;
        bounds.top += w.look.dy;
        bounds.bottom += w.look.dy;
        const auto pane = w.scrolls ? scene_.viewport(w) : client;
        const auto fits = [](float a, float b, float start, float end) {
            return end > start && b > a &&
                std::min(b, end) - std::max(a, start) + 0.01f >= std::min(b - a, end - start);
        };
        return fits(bounds.top, bounds.bottom, std::max(client.top, pane.top), std::min(client.bottom, pane.bottom)) &&
               fits(bounds.left, bounds.right, std::max(client.left, pane.left), std::min(client.right, pane.right));
    };
    if (item.id == "account.show") {
        const auto* field = scene_.find("account.password");
        const auto edit = edits_.find("account.password");
        if (!field || field->layer != item.layer || edit == edits_.end()) return false;
        if (!visible(*field) || !IsWindowVisible(edit->second) || !IsWindowEnabled(edit->second)) {
            scroll_into_view(*field);
            set_focus(item.id, true);
            return false;
        }
    }
    if (item.kind == Kind::field || !visible(item)) {
        set_focus(item.id, true);
        return false;
    }
    return true;
}

void MainWindow::activate(const std::string& id, bool from_keyboard) {
    if (!host_interactive()) return;
    const Widget* w = scene_.find(id);
    if (!w || !w->enabled || w->layer != scene_.top_layer()) return;
    if (!w->look.readable(w->rect.bottom)) return;
    const bool revealing = id == "account.show" && !ui_.show_password;
    const bool install = id == "settings.updates.install";
    if ((from_keyboard || revealing || install) && !action_target_ready(*w)) {
        if (revealing || install) std::erase(pending_activations_, id);
        return;
    }
    if (offline_smoke_ && id != "offline.retained.action" &&
        !(owner_ && ui_.tool == "settings" && id == "account.show" && app_ && app_->offline_smoke() &&
          ctx_ && &ctx_->app == app_.get())) return;
    if (w->kind == Kind::field) {
        set_focus(id, true);
        return;
    }
    if (!w->action) return;
    // Check before setting in_action_. The installer's later exit request runs the same guard again.
    if (install) {
        std::erase(pending_activations_, id);
        if (!owner_ || !ctx_ || !ctx_->install_update) return;
        if (!owner_->can_exit_for_maintenance()) {
            ctx_->copied(owner_->has_unsaved_input() || app_->proxy_config_preview().ready ?
                         "update.installUnsaved" : "update.installBusy");
            request_rebuild();
            return;
        }
    }
    if (w->icon == "info") scroll_into_view(*w);
    const std::function<void()> action = w->action;  // the scene may be rebuilt while it runs
    const bool settings = owner_ && ui_.tool == "settings";
    const bool edit_account = settings && id == "account.change";
    const bool edit_site = settings && id == "internet.add";
    activation_id_ = id;
    if (info_ && info_->visible() && id != info_anchor_) info_->dismiss();
    in_action_ = true;
    {
        // 动作里若打开菜单，菜单就贴着这个控件出现
        auto place = scene_.visible_rect(*w);
        place.left += w->look.dx;
        place.right += w->look.dx;
        place.top += w->look.dy;
        place.bottom += w->look.dy;
        const float scale = host_scale();
        RECT screen{std::lround(place.left * scale), std::lround(place.top * scale), std::lround(place.right * scale), std::lround(place.bottom * scale)};
        MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&screen), 2);
        const bool leading = id == "compact.more" && place.right < width_dip() / 2;
        const MenuAnchor anchor(hwnd_, screen, w->control == CompactControl::combo, from_keyboard, leading);
        action();
    }
    in_action_ = false;
    activation_id_.clear();
    if (rebuild_requested_) {
        rebuild_requested_ = false;
        rebuild();
    }
    if ((edit_account || edit_site) && ui_.overlays.empty() && GetForegroundWindow() == hwnd_) {
        if (edit_account && ui_.settings_edit_account) set_focus("account.account", from_keyboard);
        if (edit_site) set_focus("internet.url", from_keyboard);
    }
    update_tray();
}

void MainWindow::focus_history_search() {
    if (!history_focus_pending_) return;
    if (!ui_.history_searching || !ui_.was_showing_history || !ui_.overlays.empty() || ui_.auto_login_prompt) {
        history_focus_pending_ = false;
        return;
    }
    if (!host_interactive() || compact_window_.resizing()) return;
    if (!offline_smoke_ && GetForegroundWindow() != hwnd_) return;
    const auto* field = scene_.find("records.search");
    if (!field || field->layer != scene_.top_layer()) return;
    scroll_into_view(*field);
    const auto edit = edits_.find(field->id);
    if (edit == edits_.end() || !IsWindowVisible(edit->second) || !IsWindowEnabled(edit->second)) return;
    history_focus_pending_ = false;
    set_focus(field->id, true);
}

void MainWindow::set_focus(const std::string& id, bool keyboard) {
    if (!host_interactive()) return;
    if (info_ && info_->visible() && id != info_anchor_) info_->dismiss();
    const Widget* w = scene_.find(id);
    if (!w || w->layer != scene_.top_layer() || !w->enabled || !w->focusable) return;
    if (w->kind == Kind::field && sheet_exit_) {
        sheet_exit_.reset();
        layout_edits();
    }
    if (w->kind == Kind::field) finish_tool_reveal();
    interaction_.focused = id;
    if (keyboard) keyboard_cues_ = true;
    if (w->kind == Kind::field && control_motion_.turning()) {
        control_motion_.finish_page();
        if (!w->scrolls) layout_edits();
    }
    if (w->kind == Kind::field && w->layer > 0 && scene_.dialog_in < 1) {
        sample_sheet(scene_, 0, false);
        layout_edits();
    }
    scroll_into_view(*w);
    if (w->kind == Kind::field) {
        if (const auto edit = edits_.find(id); edit != edits_.end() &&
            IsWindowVisible(edit->second) && IsWindowEnabled(edit->second)) SetFocus(edit->second);
    } else if (GetFocus() != hwnd_) {
        SetFocus(hwnd_);
    }
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (w->kind != Kind::field) access_->focus_changed(id);
}

void MainWindow::move_focus(int delta) {
    std::vector<const Widget*> order;
    const auto available = scene_.focus_order();
    for (const Widget* w : available) {
        // One tab stop per radio group: the selected option (arrow keys move inside the group).
        if ((w->role == Role::radio || w->role == Role::tab) && !w->group.empty() && !w->checked) {
            bool group_has_checked = false;
            for (const Widget* other : available)
                if (other->group == w->group && other->checked) { group_has_checked = true; break; }
            if (group_has_checked) continue;
        }
        order.push_back(w);
    }
    if (order.empty()) return;
    int index = -1;
    for (std::size_t i = 0; i < order.size(); ++i)
        if (order[i]->id == interaction_.focused) index = static_cast<int>(i);
    const int count = static_cast<int>(order.size());
    if (index >= 0 && (index + delta < 0 || index + delta >= count) && tutorial_ && tutorial_->host_interactive())
        return tutorial_->focus_next();
    const int next = index < 0 ? (delta > 0 ? 0 : count - 1) : (index + delta + count) % count;
    set_focus(order[static_cast<std::size_t>(next)]->id, true);
}

void MainWindow::scroll_into_view(const Widget& w) {
    scroll_ = {};
    if (!w.scrolls) return;
    Layer& l = scene_.pane(w);
    const float previous = l.scroll;
    const float top = w.rect.top - l.scroll, bottom = w.rect.bottom - l.scroll;
    const float margin = focus_scroll_margin(w, l);
    if (top < l.viewport.top + margin) l.scroll -= (l.viewport.top + margin) - top;
    else if (bottom > l.viewport.bottom - margin) l.scroll += bottom - (l.viewport.bottom - margin);
    scene_.clamp_scroll(w.layer);
    const bool moved = previous != l.scroll;
    layout_edits();
    update_visual_timers();
    if (moved) rebuild_tooltips();
}

void MainWindow::scroll_by(float dy, std::optional<float> x) {
    dismiss_info();
    const int top = scene_.top_layer();
    const auto* focused = scene_.find(interaction_.focused);
    const bool right = !top && scene_.right_pane &&
        (x ? *x >= scene_.right_pane->viewport.left : focused && focused->right_pane);
    auto& pane = right ? *scene_.right_pane : scene_.layers[static_cast<std::size_t>(top)];
    if (control_motion_allowed() && IsWindowVisible(hwnd_) && std::abs(dy) < 1000.f) {
        const double now = motion_clock();
        const float limit = std::max(0.f, pane.content_height - (pane.viewport.bottom - pane.viewport.top));
        const bool same = scroll_.moving(now) && scroll_right_ == right;
        const double goal = std::clamp<double>((same ? scroll_.to : pane.scroll) + dy, 0., limit);
        if (!same) scroll_.jump(pane.scroll);
        scroll_right_ = right;
        scroll_.go(goal, now, 0.180);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }
    scroll_ = {};
    pane.scroll += dy;
    scene_.clamp_scroll(top);
    layout_edits();
    update_visual_timers();
    rebuild_tooltips();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::advance_scroll() {
    const double now = motion_clock();
    const int top = scene_.top_layer();
    auto& pane = scroll_right_ && !top && scene_.right_pane ? *scene_.right_pane : scene_.layers[static_cast<std::size_t>(top)];
    pane.scroll = static_cast<float>(scroll_.at(now));
    scene_.clamp_scroll(top);
    layout_edits();
    if (scroll_.moving(now)) return;
    scroll_ = {};
    update_visual_timers();
    rebuild_tooltips();
}

bool MainWindow::on_key(WPARAM key, bool repeated) {
    if (signal_down_) {
        if (key == VK_ESCAPE) {
            const bool hovered = ui_.history_hover.has_value();
            cancel_signal();
            if (hovered) request_rebuild();
            else update_signal_timer();
        }
        return true;
    }
    if (!interaction_.pressed.empty()) {
        if (key == VK_ESCAPE) cancel_press();
        return true;
    }
    if (info_ && info_->visible()) {
        if (key == VK_ESCAPE) { info_->dismiss(true); return true; }
        if (key == VK_TAB) { info_->focus_close(); return true; }
    }
    if (key == VK_F6 && tutorial_ && tutorial_->host_interactive()) {
        tutorial_->focus_next();
        return true;
    }
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const Widget* active = scene_.find(interaction_.focused);
    const auto top = scene_.top_layer();
    const Layer& layer = active && active->layer == top ? scene_.pane(*active) : scene_.layers[static_cast<std::size_t>(top)];
    const float page = (layer.viewport.bottom - layer.viewport.top) * 0.85f;
    switch (key) {
        case VK_TAB:
            move_focus(shift ? -1 : 1);
            return true;
        case VK_RETURN:
        case VK_SPACE:
            if (interaction_.focused.empty()) return false;
            keyboard_cues_ = true;
            if (!repeated) {
                const auto id = interaction_.focused;
                activate(id, true);
                if (key == VK_SPACE) {
                    const HWND edit = GetFocus();
                    if (edit && IsChild(hwnd_, edit)) space_focus_edit_ = edit;
                }
            }
            return true;
        case VK_ESCAPE:
            return back_compact();
        case VK_LEFT:
        case VK_UP:
        case VK_RIGHT:
        case VK_DOWN: {
            const int delta = key == VK_LEFT || key == VK_UP ? -1 : 1;
            const Widget* w = scene_.find(interaction_.focused);
            if (w && (key == VK_UP || key == VK_DOWN) && !ctrl && !shift && ui_.overlays.empty()) {
                const auto prefix = w->id.starts_with("records.row.") ? "records.row." :
                    w->id.starts_with("network.station.") ? "network.station." : "";
                if (*prefix) {
                    std::vector<std::string> rows;
                    for (const auto* item : scene_.focus_order())
                        if (item->id.starts_with(prefix)) rows.push_back(item->id);
                    const auto here = std::find(rows.begin(), rows.end(), w->id);
                    if (here != rows.end() && (delta < 0 ? here != rows.begin() : here + 1 != rows.end()))
                        set_focus(*(here + delta), true);
                    return true;
                }
            }
            if (w && w->enabled && w->step && w->group.empty() && w->control == CompactControl::combo) {
                if (repeated || !action_target_ready(*w)) return true;
                const auto step = w->step;
                in_action_ = true;
                step(delta);
                in_action_ = false;
                rebuild_requested_ = false;
                rebuild();
                return true;
            }
            if (w && w->enabled && w->step && !w->group.empty()) {
                if (repeated || !action_target_ready(*w)) return true;
                const std::string group = w->group;
                const auto dot = w->id.rfind('.');
                const int index = std::atoi(w->id.c_str() + dot + 1);
                int count = 0;
                for (const Widget& other : scene_.widgets)
                    if (other.group == group && other.layer == w->layer) ++count;
                const std::function<void(int)> step = w->step;
                in_action_ = true;
                step(delta);
                in_action_ = false;
                rebuild_requested_ = false;
                rebuild();
                if (count > 0 && ui_.overlays.empty())
                    set_focus(group + "." + std::to_string((index + delta + count) % count), true);
                return true;
            }
            if (key == VK_UP || key == VK_DOWN) {
                scroll_by(delta * 48.0f);
                return true;
            }
            return false;
        }
        case VK_PRIOR: scroll_by(-page); return true;
        case VK_NEXT: scroll_by(page); return true;
        case VK_HOME:
            if (!ctrl) return false;
            scroll_by(-1.0e6f);
            return true;
        case VK_END:
            if (!ctrl) return false;
            scroll_by(1.0e6f);
            return true;
        case 'W':
            if (!ctrl || composing_) return false;
            if (!ui_.overlays.empty() || ui_.tutorial_visible) return back_compact();
            if (owner_) SendMessageW(hwnd_, WM_CLOSE, 0, 0);
            else hide_to_tray();
            return true;
        case 'L':
        case 'I':
        case 'Y':
        case VK_OEM_COMMA: {
            if (!ctrl || !ui_.overlays.empty() || composing_ || GetKeyState(VK_MENU) < 0)
                return false;
            if (key == 'L') {
                auto& main = owner_ ? *owner_ : *this;
                if (owner_ && !app_->snapshot().unsaved_changes && !ui_.settings_edit_account)
                    main.show_and_focus();
                if (!owner_ || (!app_->snapshot().unsaved_changes && !ui_.settings_edit_account))
                    main.menu_login(AppController::LoginOrigin::panel);
                else open_tool("settings", "account");
            } else navigate_compact(key == 'Y' ? "records" : key == 'I' ? "network" : "settings");
            return true;
        }
        case 'F':
            if (!ctrl || !ui_.overlays.empty()) return false;
            if (ui_.tool == "help") set_focus("help.search", true);
            else navigate_compact("search");
            return true;
        case 'R':
            if (!ctrl) return false;
            [[fallthrough]];
        case VK_F5:
            refresh_shortcuts();
            return true;
        case 'Q':
            if (!ctrl || offline_smoke_) return false;
            PostMessageW(hwnd_, WM_COMMAND, kCmdQuit, 0);
            return true;
        case '1':
        case '2':
        case '3':
            if (!ctrl || !ui_.overlays.empty()) return false;
            navigate_compact(key == '1' ? "home" : key == '2' ? "showRecords" : "settings");
            return true;
        default: return false;
    }
}

void MainWindow::dismiss_info() {
    if (info_) info_->hide();
    info_anchor_.clear(); info_topic_.clear();
}

void MainWindow::open_info(const std::string& topic) {
    const Widget* anchor = scene_.find(activation_id_.empty() ? interaction_.focused : activation_id_);
    if (!anchor || !anchor->enabled || anchor->layer != scene_.top_layer()) return;
    if (anchor->icon != "info") {
        if (!compact_menu_info_anchor(anchor->id, topic)) return;
        scroll_into_view(*anchor);
    }
    if (info_ && info_->visible() && info_anchor_ == anchor->id && info_topic_ == topic) { info_->dismiss(); return; }
    if (!info_) info_ = std::make_unique<InfoPopover>(hwnd_);
    info_anchor_ = anchor->id; info_topic_ = topic;
    interaction_.focused = anchor->id;
    refresh_info(keyboard_cues_, true);
}

void MainWindow::refresh_info(bool keyboard, bool opening) {
    if (!info_ || info_anchor_.empty() || info_topic_.empty()) return;
    if (!opening && !info_->visible()) return;
    const Widget* anchor = scene_.find(info_anchor_);
    if (!anchor || anchor->layer != scene_.top_layer() || !anchor->enabled || !IsWindowVisible(hwnd_) || IsIconic(hwnd_)) {
        dismiss_info(); return;
    }
    const auto r = scene_.visible_rect(*anchor);
    auto viewport = scene_.viewport(*anchor);
    if (!anchor->scrolls && !anchor->right_pane && !anchor->layer)
        viewport.top -= scene_.compact_history_bar.height;
    if (anchor->scrolls && (r.top < viewport.top || r.bottom > viewport.bottom)) { dismiss_info(); return; }
    D2D1_RECT_F context{r.left, r.top, r.right, r.bottom};
    float area = 1e30f;
    for (const auto& w : scene_.widgets) {
        if (w.layer != anchor->layer || w.kind != Kind::panel || w.fill != "surface") continue;
        const auto card = scene_.visible_rect(w);
        const float candidate_area = (card.right - card.left) * (card.bottom - card.top);
        if (card.left <= r.left && card.right >= r.right && card.top <= r.top && card.bottom >= r.bottom && candidate_area < area) {
            context = card; area = candidate_area;
        }
    }
    if (area == 1e30f) {
        // Some settings headings precede their card. Protect the complete
        // heading and its following text, not just the invisible click target.
        context.left = tokens::kSpaceXxl;
        context.right = width_dip() - tokens::kSpaceXxl;
        context.top = std::max(viewport.top, r.top - tokens::kSpaceL);
        context.bottom = std::min(viewport.bottom, r.bottom + 2 * tokens::kSizeMinTarget);
    }
    // A long expanded network panel can fill the display. Protect its explained
    // header and nearby text rather than pretending the whole screen is unavailable.
    if (context.bottom - context.top > height_dip() * 0.65f) {
        context.top = std::max(viewport.top, r.top - tokens::kSpaceL);
        context.bottom = std::min(viewport.bottom, r.bottom + 2 * tokens::kSizeMinTarget);
    }
    auto screen_rect = [this](D2D1_RECT_F d) {
        POINT origin{}; ClientToScreen(hwnd_, &origin);
        const float s = dpi_ / 96.0f;
        return RECT{origin.x + static_cast<LONG>(std::floor(d.left * s)), origin.y + static_cast<LONG>(std::floor(d.top * s)),
            origin.x + static_cast<LONG>(std::ceil(d.right * s)), origin.y + static_cast<LONG>(std::ceil(d.bottom * s))};
    };
    const auto title = win::widen(copy::text("info." + info_topic_ + ".title"));
    const auto body = win::widen(copy::text("info." + info_topic_ + ".body"));
    if (!info_->show(title, body, screen_rect(r), screen_rect(context), palette_, dpi_, canvas_.text_rendering_info().text_scale, keyboard, transparency_allowed_)) dismiss_info();
}

void MainWindow::open_overlay(const std::string& name) {
    if (name == "closeWindow") {
        if (host_interactive()) PostMessageW(hwnd_, kClosePresentation, presentation_, 0);
        return;
    }
    if (name.rfind("info:", 0) == 0) { open_info(name.substr(5)); return; }
    dismiss_info();
    if (name == "account" || name == "settings" || name == "guard" || name == "network" ||
        name == "network.0" || name == "network.1" || name == "network.2" || name == "proxyAssistant" ||
        name == "settingsTab.1" || name == "settingsTab.2" || name == "saveAccountEdits" || name == "discardAccountEdits" ||
        name == "taskbarSettings" || name == "wirelessSettings" || name == "locationSettings" ||
        name == "minimizeWindow" || name == "maximizeWindow" ||
        name == "website" || name == "wifi" || name == "memory" || name == "help" || name == "about" ||
        name == "reviewAutomaticArea" || name == "reviewPanelArea" ||
        name == "more" || name == "records" || name == "back" || name == "clearHelpSearch" ||
        name == "checkUpdates" || name == "testUpdateNotice" || name == "toggleUpdates" || name == "toggleNotifications" ||
        name == "updates" || name == "releasePage" || name == "dismissUpdate" || (owner_ && name == "tutorial")) {
        navigate_compact(name);
        return;
    }
    if (name == "tutorial") {
        if (!ui_.overlays.empty()) return;
        initial_guide_ = false;
        if (auto* current = current_tutorial()) return current->show_and_focus();
        if (const auto it = tools_.find("settings"); it != tools_.end() && it->second && IsWindowVisible(it->second->hwnd_)) {
            auto& settings = *it->second;
            if (!settings.ui_.overlays.empty() || settings.composing_ || !IsWindowEnabled(settings.hwnd_)) {
                if (IsWindowEnabled(settings.hwnd_)) settings.show_and_focus();
                return;
            }
            settings.close_tool();
        }
        if (ui_.anchored || popup_.ready()) {
            finish_popup(false);
            ui_.anchored = false;
            compact_window_.reset(hwnd_);
            set_tray_frame(hwnd_, false, palette_.high_contrast);
        }
        ui_.show_password = ui_.auto_login_prompt = false;
        interaction_ = {};
        ui_.clear_website_details();
        ui_.overlays.clear(); ui_.tutorial_visible = true; ui_.tutorial_step = 1;
        ui_.tutorial_entered_at = AppController::wall_now();
        focus_tutorial(*ctx_); return;
    }

    if (!ui_.overlays.empty() && ui_.overlays.back() == name) return;
    if (std::find(ui_.overlays.begin(), ui_.overlays.end(), name) != ui_.overlays.end()) return;
    overlay_focus_.push_back(interaction_.focused);
    ui_.show_password = false;
    ui_.begin_confirmation();
    ui_.overlays.push_back(name);
    if (name == "settingsDirty") restore_focus_ = "settings.dirty.cancel";
    else if (name == "accountDelete") restore_focus_ = "account.deleteCancel";
    else if (name == "proxyRestore") restore_focus_ = "proxy.restoreCancel";
    else if (name == "proxyDiscard") restore_focus_ = "proxy.discardCancel";
    if (name == "help") ui_.expanded_help_faq.clear();
    if (name == "about") ui_.reset_about_presentation();
    if (name == "account") ui_.account_feedback.clear();
    interaction_ = {};
    request_rebuild();
}

void MainWindow::close_overlay() {
    if (ui_.overlays.empty()) {
        if (ui_.tutorial_visible) finish_tutorial();
        return;
    }
    const std::string top = ui_.overlays.back();
    // 先释放真实弹层。退场只绘制装饰和标签，不保留输入、命令或辅助节点。
    if (owner_ && !hiding_ && control_motion_allowed() && IsWindowVisible(hwnd_) &&
        !IsIconic(hwnd_) && scene_.top_layer() == 1 && ui_.overlays.size() == 1 && sheet_elapsed_ > 0) {
        sheet_exit_.emplace(SheetExit{{}, motion_clock() + sheet_elapsed_, ui_.settings_tab});
        auto& image = sheet_exit_->image;
        image.layers.push_back(scene_.layers.back());
        for (const auto& item : scene_.widgets) {
            if (item.layer != 1 || item.secret) continue;
            auto& shape = image.widgets.emplace_back(item);
            shape.action = {};
            shape.step = {};
            shape.name.clear();
            shape.id.clear();
            shape.focusable = shape.live = false;
            shape.role = Role::none;
            if (shape.kind == Kind::field) { shape.text.clear(); shape.detail.clear(); }
        }
    }
    if (top == "settingsDirty") account_change_.reset();
    if (top == "account") ui_.show_password = false;
    if (top == "websiteResult") ui_.clear_website_details();
    if (top == "wifiName" || top == "memoryRename") ui_.clear_network_edit();
    if (top == "network") app_->cancel_compat();
    if (top == "proxyAssistant") { app_->close_proxy_assistant(); app_->cancel_compat(); }
    ui_.overlays.pop_back();
    if (!overlay_focus_.empty()) {
        restore_focus_ = overlay_focus_.back();
        overlay_focus_.pop_back();
    }
    interaction_ = {};
    request_rebuild();
}

void MainWindow::menu_login(AppController::LoginOrigin origin) {
    if (owner_ || !app_ || !ctx_ || quitting_ || exit_prompt_ || !IsWindowEnabled(hwnd_)) return;
    if (offline_smoke_ && (!app_->offline_smoke() || &ctx_->app != app_.get())) return;
    if (origin == AppController::LoginOrigin::panel && !host_interactive()) return;
    if (!ui_.overlays.empty() || ui_.auto_login_prompt || ui_.tutorial_visible) { show_and_focus(); return; }
    const auto state = menu_state(*app_);
    if (Tray::login(state) == Tray::Login::unavailable) { update_tray(); return; }
    if (ctx_->pending_area(state) || app_->account_area_review_required()) return navigate_compact("reviewPanelArea");
    const auto shown = compact_status(*app_, state, status::present(status::input_from(state)),
                                      AppController::wall_now(), ui_.declined_prompt(state, *app_));
    if (shown.offers("loginRemember")) show_and_focus();
    else if (shown.offers("loginForm")) { show_and_focus(); compact_login(*ctx_); }
    else if (shown.offers("login")) compact_login(*ctx_, origin);
    else if (!state.has_saved || state.unsaved_changes) open_tool("settings", "account");
    else show_and_focus();
}

void MainWindow::observe_panel_feedback(const EngineSnapshot& snap, double now) {
    if (owner_) return;
    const auto& path = app_->network().path;
    if (app_->observing_network() && path.usable && path.identity && !path.identity->empty()) {
        if (last_panel_network_ && last_panel_network_ != path.identity && recovery_.epoch != snap.epoch) {
            ui_.home_changed_epoch = snap.epoch;
            ui_.home_changed_until = now + 5;
        }
        last_panel_network_ = path.identity;
    }
    if (ui_.home_feedback_epoch != snap.epoch || ui_.home_feedback_until <= now ||
        (ui_.home_recovery_id && (!recovery_.current(snap, now) || *ui_.home_recovery_id != snap.completed_automatic_id))) {
        ui_.home_recovery_id.reset();
        ui_.home_feedback_until = 0;
        ui_.home_feedback.clear();
    }
    recovery_.observe(snap, now, !IsWindowVisible(hwnd_) || IsIconic(hwnd_));
}

// A positive quick probe is enough for monitoring, but not for a recovery receipt.
static bool confirmed_recovery(const EngineSnapshot& snap, double now) {
    return snap.automatic_recovery_verified && !snap.busy && !snap.sleeping && snap.mode == MonitoringMode::recover &&
        snap.status == EngineStatus::online && snap.online && !snap.submission_pending &&
        snap.current_attempt_at && snap.last_attempt && snap.last_attempt->credential_submission_started &&
        snap.last_attempt->outcome == Outcome::success && snap.last_report &&
        snap.last_report->complete_base_passed() && !snap.last_report->apple.authentication_required &&
        !snap.last_report->microsoft.authentication_required && compact_fresh(snap.checked_at, now) &&
        *snap.checked_at >= *snap.current_attempt_at;
}

void MainWindow::RecoveryObservation::observe(const EngineSnapshot& snap, double now, bool hidden) {
    const bool eligible = !snap.sleeping && snap.mode == MonitoringMode::recover &&
                          snap.busy_kind != OperationKind::manual;
    if (!eligible || epoch != snap.epoch || generation != snap.generation) {
        *this = {};
        epoch = snap.epoch;
        generation = snap.generation;
        prior_attempt = snap.current_attempt_at;
        completed = snap.completed_automatic_id;
    }
    if (!eligible) return;
    if (restored && (completed != snap.completed_automatic_id || !confirmed_recovery(snap, now)))
        restored.reset();
    const auto& report = snap.last_report;
    const bool lost = report && report->apple.state != EndpointState::cancelled &&
        report->microsoft.state != EndpointState::cancelled && (report->apple.state != EndpointState::notCompleted ||
        report->microsoft.state != EndpointState::notCompleted) &&
        (!report->online() || report->apple.authentication_required || report->microsoft.authentication_required);
    if (lost && compact_fresh(snap.checked_at, now)) {
        if (!offline_since) offline_since = snap.checked_at;
        restored.reset();
    }
    if (snap.busy_kind == OperationKind::automatic) automatic = true;
    if (snap.busy) return;
    if (hidden && automatic && offline_since && snap.completed_automatic_id > completed &&
        snap.current_attempt_at && prior_attempt != snap.current_attempt_at &&
        *snap.current_attempt_at >= *offline_since && confirmed_recovery(snap, now)) {
        restored = offline_since;
    }
    if (!lost && snap.online) offline_since.reset();
    completed = snap.completed_automatic_id;
    prior_attempt = snap.current_attempt_at;
    automatic = false;
}

bool MainWindow::RecoveryObservation::current(const EngineSnapshot& snap, double now) const {
    return snap.epoch == epoch && snap.generation == generation && completed == snap.completed_automatic_id &&
        prior_attempt == snap.current_attempt_at && confirmed_recovery(snap, now);
}

std::optional<double> MainWindow::RecoveryObservation::take(const EngineSnapshot& snap,
                                                           const CompactStatus& state, double now) {
    if (!restored) return {};
    if (!current(snap, now)) {
        restored.reset();
        return {};
    }
    if (state.headline != "compact.state.online" || state.asking || state.dual || state.system_only || state.protected_online ||
        state.auto_paused || state.subtitle != state.network) return {};
    return std::exchange(restored, std::nullopt);
}

void MainWindow::show_recovery_feedback() {
    if (owner_ || !app_ || !recovery_.restored || ui_.auto_login_prompt || !ui_.overlays.empty()) return;
    const auto snap = app_->snapshot();
    const auto now = AppController::wall_now();
    if (now < ui_.home_feedback_until) return;
    const auto state = compact_status(*app_, snap, status::present(status::input_from(snap)), now, ui_.declined_prompt(snap, *app_));
    const auto loss = recovery_.take(snap, state, now);
    if (!loss) return;
    ui_.home_feedback = F("compact.panel.restored", {{"time", clock_text(*loss)}});
    ui_.home_feedback_until = now + 5;
    ui_.home_recovery_id = snap.completed_automatic_id;
    ui_.home_feedback_epoch = snap.epoch;
}

void MainWindow::update_tray(bool prepare_only) {
    if (!app_) return;
    if (owner_) { owner_->refresh_windows(); return; }
    const EngineSnapshot snap = app_->snapshot();
    const auto status = compact_status(*app_, snap, status::present(status::input_from(snap)),
                                       AppController::wall_now(), ui_.declined_prompt(snap, *app_));
    auto message = U(status.headline);
    if (status.headline == "compact.state.online" && !status.auto_paused && !status.network.empty())
        message += "，" + win::narrow(status.network);
    else if (!status.subtitle.empty()) message += "，" + win::narrow(status.subtitle);
    if (read_only_) message = U("settings.readOnlyMode") + "：" + message;
    tray_.set_update_version(ui_.update_available ? win::narrow(ui_.update_version) : std::string{});
    tray_.update(status.tray_state, taskbar_dark_, F("tray.panelTooltip", {{"status", message}}),
                 reduce_motion_ || palette_.high_contrast || visuals_paused() || limit_motion());
    if (prepare_only) return;
    KillTimer(hwnd_, kTimerExpiry);
    const auto now = AppController::wall_now();
    observe_panel_feedback(snap, now);
    auto due = compact_next_expiry(*app_, now);
    if (host_interactive()) {
        const auto minute = status.subtitle_refresh ? status.subtitle_refresh : compact_minute_boundary(status.checked_at, now);
        if (minute && (!due || *minute < *due)) due = minute;
        for (const auto end : {ui_.home_feedback_until, ui_.home_changed_until})
            if (end > now && (!due || end < *due)) due = end;
    }
    if (snap.cooldown_remaining && (!due || now + *snap.cooldown_remaining < *due))
        due = now + *snap.cooldown_remaining;
    if (due)
        SetTimer(hwnd_, kTimerExpiry, static_cast<UINT>(std::clamp(std::ceil((*due - now) * 1000), 30., 300000.)), nullptr);
    schedule_updates();
    update_notices(snap, status);
}

void MainWindow::schedule_dismissal(bool enable) {
    KillTimer(hwnd_, CompactWindow::dismissal_timer);
    dismiss_presentation_ = 0;
    dismiss_after_ = 0;
    if (enable && !owner_ && !ui_.tutorial_visible && (!offline_smoke_ || exercise_popup_) && !hiding_ && !quitting_ && ui_.anchored &&
        IsWindowVisible(hwnd_) && SetTimer(hwnd_, CompactWindow::dismissal_timer, 120, nullptr)) {
        dismiss_presentation_ = presentation_;
        dismiss_after_ = GetTickCount64() + 120;
    }
}

void MainWindow::dismiss_if_outside(ULONGLONG now, bool button_down, HWND foreground) {
    if (!dismiss_presentation_ || dismiss_presentation_ != presentation_ || now < dismiss_after_ || button_down) return;
    schedule_dismissal(false);
    if (!owner_ && ui_.anchored && !needs_wide_page(ui_) && !quitting_ && !in_action_ &&
        !compact_window_.dragging() && !tray_.menu_open() && IsWindowVisible(hwnd_) &&
        IsWindowEnabled(hwnd_) && !CompactWindow::same_app(foreground) &&
        !CompactWindow::has_visible_owner_popup(hwnd_)) hide_to_tray();
}

void MainWindow::end_presentation() {
    if (!owner_ && ui_.compact) ++ui_.confirmation_serial;
    history_focus_pending_ = false;
    if (!++presentation_) ++presentation_;
    schedule_dismissal(false);
    pending_activations_.clear();
    cancel_press();
    cancel_signal();
    if (access_) access_->invalidate_nodes();
}

bool MainWindow::locate_tray_icon(WPARAM pos, UINT event, bool reanchor) {
    RECT icon{};
    SIZE size{};
    POINT center{};
    if (offline_smoke_) {
        if (!event && !exercise_popup_) return false;
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
        const auto& work = monitor.rcWork;
        const int icon_px = std::max(1, GetSystemMetricsForDpi(SM_CXSMICON, GetDpiForWindow(hwnd_)));
        // Keep the synthetic icon on this monitor even with an auto-hidden taskbar.
        center = {work.left + (work.right - work.left) / 2,
                  std::min(monitor.rcMonitor.bottom - 1, work.bottom + icon_px / 2)};
        if (exercise_popup_) size = {icon_px, icon_px};
    }
    else if (tray_.icon_rect(icon) && !IsRectEmpty(&icon)) {
        center = {(icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2};
        size = {icon.right - icon.left, icon.bottom - icon.top};
    } else if (reanchor) {
        const auto prior = compact_window_.tray_layout(hwnd_);
        if (!prior) return false;
        center = {static_cast<LONG>(prior->origin.x), static_cast<LONG>(prior->origin.y)};
        if (!MonitorFromPoint(center, MONITOR_DEFAULTTONULL)) {
            MONITORINFO display{sizeof display};
            if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &display)) return false;
            center = {display.rcWork.right, display.rcWork.bottom};
        }
    } else if (event) center = tray_fallback(tray_, pos, event);
    else return false;
    if (reanchor) compact_window_.reanchor(center, size);
    else compact_window_.anchor(center, size);
    return true;
}

void MainWindow::show_from_shell(bool focus, WPARAM pos, UINT event) {
    if (!owner_ && app_) {
        if (initial_guide_) return open_overlay("tutorial");
        if (auto* current = current_tutorial()) return current->show_and_focus();
    }
    const bool profile = offline_smoke_ && exercise_controls_ && !owner_;
    if (profile) smoke_open_ = {motion_clock()};
    const bool entering = !owner_ && app_ && (!IsWindowVisible(hwnd_) || IsIconic(hwnd_));
    if (entering && (event == NIN_SELECT || event == WM_LBUTTONUP)) keyboard_cues_ = false;
    if (!owner_ && app_ && !IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        // A launch or shortcut has no pointer anchor. Keep setup and drafts in
        // a persistent window, and never attach to an arbitrary cursor position.
        const auto snap = app_->snapshot();
        const bool configured = snap.has_saved && !snap.unsaved_changes && !app_->credential_read_failed() &&
            !ui_.auto_login_prompt && !needs_wide_page(ui_) && !ui_.network_edit_pending();
        ui_.anchored = (event || configured) && locate_tray_icon(pos, event);
        if (ui_.anchored && popup_.ready() && !tray_transition_.opening()) {
            ui_.page = closing_page_;
            ui_.advanced_network = closing_details_;
        }
    }
    if (profile) smoke_open_.anchor = motion_clock();
    present_window(focus);
    if (profile) smoke_open_.ready = motion_clock();
}

void MainWindow::present_window(bool focus) {
    const bool minimized = IsIconic(hwnd_) != FALSE;
    schedule_dismissal(false);
    if (!IsWindowVisible(hwnd_) || minimized) end_presentation();
    if (owner_ && hiding_) {
        KillTimer(hwnd_, tool_exit_timer);
        hiding_ = false;
        compact_window_.reverse_tool_exit();
        if (ui_.settings_edit_account || ui_.tutorial_visible || !ui_.overlays.empty())
            compact_window_.finish_reveal(hwnd_);
        rebuild(true);
    }
    const bool fresh = !IsWindowVisible(hwnd_) && !minimized;
    const bool from_icon = fresh && !owner_ && !tray_transition_.live() && !tray_transition_.opening();
    const auto launch = from_icon && ui_.anchored ? std::optional<double>{popup_clock()} : std::nullopt;
    if (fresh || minimized) show_recovery_feedback();
    if (fresh) {
        rebuild(true);
        // 直接跳到账号编辑的入口要立即接收按键。普通工具窗先画掩码和
        // 提示，位置固定的原生输入框等缩放结束再接手。
        const bool allow = !ui_.anchored && !visuals_paused() && !reduce_motion_ &&
            !palette_.high_contrast && ui_.overlays.empty() && !ui_.tutorial_visible &&
            (owner_ ? ((!offline_smoke_ || exercise_controls_ || owner_->exercise_popup_) &&
                !ui_.settings_edit_account && !composing_ && edit_id(GetFocus()).empty()) :
                (!offline_smoke_ && visible_edits_.empty()));
        if (compact_window_.begin_reveal(hwnd_, ui_.anchored, allow, owner_ != nullptr) &&
            compact_window_.revealing_tool() && !visible_edits_.empty()) layout_edits();
        // Prepare the signal before the first present.
        if (!offline_smoke_ && !visuals_paused())
            canvas_.update_motion(scene_, true, reduce_motion_ || palette_.high_contrast);
        if (offline_smoke_ && exercise_controls_) smoke_open_.rebuilt = motion_clock();
        if (ui_.anchored || popup_.ready()) start_popup(true, launch);
        // Only direct presentation needs a painted client under ShowWindow.
        if (!popup_.covered() && !paint_frame(false)) paint_frame(false);
    }
    // Continue from the submitted mark through host activation.
    const bool flying = from_icon && ui_.anchored && popup_.covered();
    const auto presented = flying ? popup_clock() : 0.;
    ShowWindow(hwnd_, minimized ? SW_RESTORE : focus ? SW_SHOW : SW_SHOWNORMAL);
    if (offline_smoke_ && exercise_controls_) smoke_open_.shown = motion_clock();
    if (!popup_.ready() || !tray_transition_.opening() || scene_dirty_) rebuild();
    // The projection has already cleared and covered the host. Direct windows
    // and native edits still need synchronous painting before activation.
    if (!popup_.covered() || !visible_edits_.empty())
        RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    if (fresh && owner_) compact_window_.tool_presented();
    if (!offline_smoke_) (owner_ ? owner_ : this)->tray_.clear_issue();
    if (focus && !offline_smoke_ && GetForegroundWindow() != hwnd_) SetForegroundWindow(hwnd_);
    if (fresh && ui_.anchored && !popup_.align_opening()) finish_popup(true);
    if (offline_smoke_ && exercise_controls_) smoke_open_.aligned = motion_clock();
    if (!owner_ && (fresh || minimized)) update_tray();
    if (flying && ui_.anchored && popup_.covered() && tray_transition_.opening() &&
        IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
        const auto now = popup_clock();
        if (now > presented) {
            advance_popup(now);
            if (offline_smoke_ && exercise_controls_ && !smoke_open_.moving && tray_transition_.progress().expand > 0)
                smoke_open_.moving = motion_clock();
        }
    }
}

void MainWindow::show_and_focus() {
    if (tray_guide()) return show_tray_guide(true);
    present_window(true);
}

void MainWindow::hide_to_tray() {
    dismiss_info();
    if (owner_) { close_tool(); return; }
    if (ui_.tutorial_visible) finish_tutorial();
    if (!quitting_ && app_) app_->cancel_pending_panel_login();
    if (!offline_smoke_ && !tray_.ready()) {
        tray_.add(hwnd_, instance_);
        update_tray();
        if (!tray_.ready()) { ShowWindow(hwnd_, SW_MINIMIZE); return; }
    }
    if (!IsWindowVisible(hwnd_) && popup_.ready() && !tray_transition_.opening()) return;
    hiding_ = true;
    restore_attached_ = false;
    end_presentation();
    closing_page_ = ui_.page;
    closing_details_ = ui_.advanced_network;
    if (ui_.anchored && IsWindowVisible(hwnd_)) start_popup(false);
    else finish_popup(false);
    ShowWindow(hwnd_, SW_HIDE);
    popup_drawing_ = true;
    popup_.reveal();
    popup_drawing_ = false;
    hiding_ = false;
    compact_window_.reset(hwnd_);
    if (std::find(ui_.overlays.begin(), ui_.overlays.end(), "proxyAssistant") != ui_.overlays.end()) {
        app_->close_proxy_assistant();
        app_->cancel_compat();
    }
    ui_.show_password = ui_.auto_login_prompt = ui_.tutorial_visible = false;
    ui_.advanced_network = ui_.return_network = ui_.anchored = false;
    set_tray_frame(hwnd_, false, palette_.high_contrast);
    ui_.page = ui_.return_page = Page::connection;
    ui_.return_scroll = 0;
    ui_.home_focus.clear();
    ui_.return_focus.clear();
    if (ui_.network_edit_pending()) ++ui_.confirmation_serial;
    else {
        ui_.overlays.clear();
        overlay_focus_.clear();
        ui_.clear_network_edit();
    }
    if (ui_.history_searching || !ui_.search.empty()) {
        ui_.search.clear();
        ui_.history_searching = false;
        ui_.history_selection.reset();
        ui_.history_offset = 0;
        ui_.history_limit = 8;
        ui_.history_scroll = 0;
    }
    clear_edit("records.search");
    ui_.clear_website_details();
    restore_focus_.clear();
    interaction_ = {};
    if (!scene_.layers.empty()) scene_.layers.front().scroll = 0;
    clear_account_edits();
    scene_dirty_ = true;
    schedule_renderer();
}

void MainWindow::schedule_renderer() {
    if (!quitting_ && !offline_smoke_ && !read_only_ && !owner_ && popup_.needs_warm_up() && popup_motion_allowed())
        SetTimer(hwnd_, kTimerRenderer, 240, nullptr);
}

bool MainWindow::paint_frame(bool smoke_progress) {
    if (!app_ || !canvas_.begin(compact_window_.alpha())) return false;
    if (popup_.covered()) {
        canvas_.clear({});
        return canvas_.end();
    }
    Interaction shown = interaction_;
    const auto active_edit = edit_id(GetFocus());
    const Widget* focused = scene_.find(shown.focused);
    if (!active_edit.empty()) shown.focused = active_edit;
    else if (!keyboard_cues_ || (focused && focused->kind == Kind::field) ||
             (info_ && info_->visible() && GetFocus() == info_->host_window())) shown.focused.clear();
    scene_.resizing = compact_window_.resizing();
    const auto live_count = scene_.widgets.size();
    for (auto& old : closing_facts_) scene_.widgets.push_back(std::move(old));
    if (!owner_ || !hiding_) update_looks(scene_, shown);
    if (closing_facts_.empty()) scene_.widgets.resize(live_count);
    const bool entering = compact_window_.revealing_tool();
    const float width = width_dip(), height = height_dip();
    auto background = scene_.backdrop(palette_, canvas_.has_backdrop());
    if (entering) {
        canvas_.set_zoom(compact_window_.tool_scale(), D2D1::Point2F(width / 2, height / 2));
        if (background.a < 1) background.a *= compact_window_.alpha();
    }
    paint(canvas_, palette_, scene_, shown, width, height, spin_, background);
    if (sheet_exit_)
        paint(canvas_, palette_, sheet_exit_->image, {}, width, height, spin_, background, true);
    for (std::size_t i = 0; i < closing_facts_.size(); ++i)
        closing_facts_[i] = std::move(scene_.widgets[live_count + i]);
    scene_.widgets.resize(live_count);
    if (entering) {
        canvas_.set_zoom(1, {});
        canvas_.set_scroll(0);
    }
    if (compact_window_.alpha() < 1) canvas_.reveal(background, compact_window_.alpha());
    if (!canvas_.end()) return false;
    if (popup_drawing_ && popup_.handed_off()) popup_.native_painted();
    if (offline_smoke_) {
        ++smoke_result_.render_frames;
        if (!IsWindowVisible(hwnd_)) ++smoke_result_.hidden_frames_prepared;
        smoke_result_.scene_widgets = std::max(smoke_result_.scene_widgets, static_cast<int>(scene_.widgets.size()));
        auto& totals = owner_ ? owner_->smoke_result_ : smoke_result_;
        if (owner_) ++totals.render_frames;
        const std::string page = owner_ ? (ui_.tool == "proxyAssistant" ? "settings" : ui_.tool) :
            ui_.page == Page::records ? "records" : "connection";
        auto& pages = totals.native_painted_pages;
        if (std::find(pages.begin(), pages.end(), page) == pages.end()) pages.push_back(page);
        if (smoke_progress && !owner_ && !smoke_started_) {
            PostMessageW(hwnd_, WM_APP + 10, 0, 0);
        }
    }
    return true;
}

bool MainWindow::verify_smoke_window_presentation() {
    if (!offline_smoke_ || smoke_result_.window_presentations_checked) return true;
    RECT normal{};
    GetClientRect(hwnd_, &normal);
    const int submissions = app_->runtime_evidence().fake_auth_submissions.load();
    Microsoft::WRL::ComPtr<IRawElementProviderFragment> retained;
    Microsoft::WRL::ComPtr<IInvokeProvider> retained_invoke;
    const auto retained_specimen = [this, &retained, &retained_invoke](bool enqueue) {
        std::erase_if(scene_.widgets, [](const Widget& widget) { return widget.id == "offline.retained.action"; });
        Widget target; target.kind = Kind::panel; target.id = "offline.retained.action"; target.name = L"Offline retained action";
        target.rect = D2D1::RectF(0, 0, tokens::kSizeMinTarget, tokens::kSizeMinTarget);
        target.scrolls = false; target.role = Role::button; target.focusable = true;
        target.action = [this] { ++smoke_result_.background_uia_visible_invocations; };
        scene_.widgets.push_back(std::move(target));
        retained_invoke.Reset(); retained.Attach(access_->retained_node_for_smoke("offline.retained.action"));
        if (!retained || FAILED(retained.As(&retained_invoke)) || !retained_invoke) return false;
        if (enqueue && (FAILED(retained_invoke->Invoke()) || pending_activations_.empty())) return false;
        HWND edit = ensure_edit("records.search", false);
        syncing_edits_ = true; SetWindowTextW(edit, L"fixture hidden edit"); syncing_edits_ = false;
        SetWindowPos(edit, nullptr, 0, 0, 0, 0, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return true;
    };
    const auto background_update = [this, submissions, &retained, &retained_invoke] {
        const auto builds = smoke_scene_builds_;
        const int frames = smoke_result_.render_frames;
        const int actions = smoke_result_.background_uia_visible_invocations;
        const auto samples = app_->health().items().size();
        const int probes = app_->runtime_evidence().fake_probe_calls.load();
        const auto next_mode = app_->settings().probe == ProbeMode::quick ? ProbeMode::complete : ProbeMode::quick;
        app_->check();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (std::chrono::steady_clock::now() < deadline) {
            // Exercise the actual message path, including Controller inbox/queue
            // handoffs. This window owns only the isolated fake runtime.
            SendMessageW(hwnd_, kMsgChanged, 0, 0);
            if (!app_->snapshot().busy && app_->runtime_evidence().fake_probe_calls == probes) app_->check();
            if (!app_->snapshot().busy && app_->health().items().size() > samples) {
                app_->set_probe(next_mode);
                if (app_->settings().probe == next_mode) break;
            }
            Sleep(1);
        }
        for (int message = 0; message < 10; ++message) {
            SendMessageW(hwnd_, kMsgChanged, 0, 0);
            ++smoke_result_.background_change_messages;
        }
        const auto focused = interaction_.focused;
        const auto search = ui_.search;
        if (!hidden_access_locked(retained.Get(), *access_, "offline.retained.action")) {
            smoke_result_.failure = "hiddenProviderReopened";
            return false;
        }
        SendMessageW(hwnd_, WM_KEYDOWN, VK_F5, 0);
        SendMessageW(hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(1, 1));
        SendMessageW(hwnd_, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), 0);
        const bool queue_cleared = pending_activations_.empty() && GetCapture() != hwnd_;
        const bool invoke_denied = retained_invoke && FAILED(retained_invoke->Invoke());
        const bool focus_denied = retained && FAILED(retained->SetFocus());
        Microsoft::WRL::ComPtr<IRawElementProviderFragmentRoot> retained_root;
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> retained_root_fragment;
        const bool root_focus_denied = retained && SUCCEEDED(retained->get_FragmentRoot(&retained_root)) &&
            retained_root && SUCCEEDED(retained_root.As(&retained_root_fragment)) &&
            retained_root_fragment && FAILED(retained_root_fragment->SetFocus());
        host_activate("offline.retained.action"); host_set_focus("offline.retained.action"); set_focus("offline.retained.action", true);
        const bool entrance_denied = pending_activations_.empty();
        // Independently exercise dispatch after a request has crossed admission.
        pending_activations_.push_back("offline.retained.action");
        SendMessageW(hwnd_, kMsgActivateWidget, presentation_, 0);
        const auto edit = edits_.find("records.search");
        if (edit != edits_.end()) {
            SendMessageW(edit->second, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"unaccepted hidden edit"));
            SendMessageW(edit->second, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L"unaccepted replacement"));
            SendMessageW(edit->second, WM_UNDO, 0, 0);
            SendMessageW(edit->second, EM_UNDO, 0, 0);
            on_edit_changed(edit->second);
        }
        const bool edit_denied = edit != edits_.end() && ui_.search == search &&
            (IsIconic(hwnd_) ? window_text(edit->second) == L"fixture hidden edit" :
             GetWindowTextLengthW(edit->second) == 0 && !SendMessageW(edit->second, EM_CANUNDO, 0, 0));
        smoke_result_.background_change_rebuilds += smoke_scene_builds_ - builds;
        if (smoke_scene_builds_ != builds || smoke_result_.render_frames != frames || !scene_dirty_ ||
            app_->settings().probe != next_mode || app_->health().items().size() <= samples ||
            app_->runtime_evidence().fake_probe_calls <= probes || app_->snapshot().busy ||
            app_->runtime_evidence().fake_auth_submissions != submissions || !queue_cleared || !invoke_denied || !focus_denied ||
            !root_focus_denied || !entrance_denied || !pending_activations_.empty() || interaction_.focused != focused ||
            !edit_denied || smoke_result_.background_uia_visible_invocations != actions) {
            smoke_result_.failure = "backgroundChangeLayoutOrControllerInvalid";
            return false;
        }
        ++smoke_result_.background_uia_blocks;
        ++smoke_result_.background_model_updates;
        return true;
    };
    const auto fresh_invocation = [this, &retained_specimen, &retained_invoke, &retained] {
        if (!restored_access_renewed(retained.Get())) return false;
        const int before = smoke_result_.background_uia_visible_invocations;
        if (!retained_specimen(false) || FAILED(retained_invoke->Invoke())) return false;
        SendMessageW(hwnd_, kMsgActivateWidget, presentation_, 0);
        const bool invoked = smoke_result_.background_uia_visible_invocations == before + 1 && pending_activations_.empty();
        std::erase_if(scene_.widgets, [](const Widget& widget) { return widget.id == "offline.retained.action"; });
        ShowWindow(edits_.at("records.search"), SW_HIDE);
        return invoked;
    };
    const auto restored = [this, &normal](int frames, bool maximized) {
        RECT current{};
        GetClientRect(hwnd_, &current);
        const auto* signal = scene_.find("home.signal");
        return IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && (IsZoomed(hwnd_) != FALSE) == maximized &&
            (maximized || std::abs((normal.right - normal.left) - (current.right - current.left)) <= 1) &&
            smoke_result_.render_frames > frames && !scene_dirty_ && signal && ui_.home_presentation &&
            ui_.home_presentation->revision.report == app_->report_revision() && !GetUpdateRect(hwnd_, nullptr, FALSE);
    };
    for (int cycle = 0; cycle < 3; ++cycle) {
        if (!retained_specimen(true)) { smoke_result_.failure = "retainedProviderFixtureUnavailable"; return false; }
        hide_to_tray();
        const int frames = smoke_result_.render_frames, prepared = smoke_result_.hidden_frames_prepared;
        const bool hidden = !IsWindowVisible(hwnd_);
        if (!background_update()) return false;
        SendMessageW(hwnd_, kMsgTray, 0, NIN_SELECT);
        if (!hidden || !restored(frames, false) || smoke_result_.hidden_frames_prepared <= prepared) {
            smoke_result_.failure = "trayRestorePresentationIncomplete"; return false;
        }
        if (!fresh_invocation()) { smoke_result_.failure = "freshProviderAfterRestoreUnavailable"; return false; }
        ++smoke_result_.background_latest_presentations;
        ++smoke_result_.window_presentations_checked;
    }
    int frames = smoke_result_.render_frames;
    SendMessageW(hwnd_, win::SingleInstance::activation_message(), 0, 0);
    if (!restored(frames, false)) { smoke_result_.failure = "visibleActivationPresentationIncomplete"; return false; }
    ++smoke_result_.window_presentations_checked;
    hide_to_tray();
    show_and_focus();
    if (ui_.anchored) { smoke_result_.failure = "detachedActivationInvalid"; return false; }
    ShowWindow(hwnd_, SW_MAXIMIZE);
    hide_to_tray();
    frames = smoke_result_.render_frames;
    SendMessageW(hwnd_, kMsgTray, 0, NIN_KEYSELECT);
    if (!ui_.anchored || !restored(frames, false)) { smoke_result_.failure = "maximizedTrayReturnNotCompact"; return false; }
    ++smoke_result_.window_presentations_checked;
    ShowWindow(hwnd_, SW_RESTORE);
    if (!retained_specimen(true)) { smoke_result_.failure = "retainedProviderFixtureUnavailable"; return false; }
    ShowWindow(hwnd_, SW_MINIMIZE);
    frames = smoke_result_.render_frames;
    const bool minimized = IsIconic(hwnd_) != FALSE;
    if (!background_update()) return false;
    SendMessageW(hwnd_, kMsgTray, 0, NIN_KEYSELECT);
    if (!minimized || !restored(frames, false) || app_->runtime_evidence().fake_auth_submissions.load() != submissions) {
        smoke_result_.failure = "minimizedTrayRestorePresentationIncomplete"; return false;
    }
    if (!fresh_invocation()) { smoke_result_.failure = "freshProviderAfterRestoreUnavailable"; return false; }
    ++smoke_result_.background_latest_presentations;
    ++smoke_result_.window_presentations_checked;
    std::printf("Background state updates: %d messages, %u scene builds, %d model updates, %d current presentations\n",
        smoke_result_.background_change_messages, smoke_result_.background_change_rebuilds,
        smoke_result_.background_model_updates, smoke_result_.background_latest_presentations);
    return true;
}

// ---------------- message handling ----------------
void MainWindow::cancel_press() {
    pending_network_rename_ = {};
    if (interaction_.pressed.empty()) return;
    interaction_.pressed.clear();
    if (GetCapture() == hwnd_) ReleaseCapture();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void MainWindow::update_frame_margins() {
    const int height = canvas_.has_backdrop() ? -1 : 1;
    if (height == frame_height_px_) return;
    const MARGINS margins = height < 0 ? MARGINS{-1, -1, -1, -1} : MARGINS{0, 0, height, 0};
    if (SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &margins))) frame_height_px_ = height;
}

MainWindow::ExitDialogScope::ExitDialogScope(MainWindow& root) : root_(root) {
    disabled_.reserve(root_.tools_.size());
    root_.exit_prompt_ = true;
    for (const auto& [name, tool] : root_.tools_) {
        if (tool && IsWindowEnabled(tool->hwnd_)) {
            disabled_.push_back(tool->hwnd_);
            EnableWindow(tool->hwnd_, FALSE);
        }
    }
}

MainWindow::ExitDialogScope::~ExitDialogScope() {
    for (const auto hwnd : disabled_) {
        if (IsWindow(hwnd)) EnableWindow(hwnd, TRUE);
    }
    root_.exit_prompt_ = false;
}

bool MainWindow::has_unsaved_input() const {
    const auto snap = app_->snapshot();
    const auto pending = [&](const UiState& ui) { return ui.pending_input(snap); };
    return snap.unsaved_changes || pending(ui_) ||
        std::any_of(tools_.begin(), tools_.end(), [&](const auto& item) { return item.second && pending(item.second->ui_); });
}

bool MainWindow::has_open_work() const {
    const auto writing = [](const MainWindow& host) {
        return host.in_action_ || !IsWindowEnabled(host.hwnd_) || host.composing_ ||
               CompactWindow::has_visible_owner_popup(host.hwnd_);
    };
    return exit_prompt_ || app_->diagnostics_export_running() || app_->diagnostics_export_picking() || writing(*this) ||
        std::any_of(tools_.begin(), tools_.end(), [&](const auto& item) { return item.second && writing(*item.second); });
}

bool MainWindow::can_exit_for_maintenance() const {
    if (!app_ || owner_ || quitting_ || read_only_ || offline_smoke_ || !ui_.overlays.empty() ||
        tray_.menu_open() || ui_.tutorial_visible || has_open_work() || has_unsaved_input() ||
        app_->proxy_config_preview().ready || app_->compat().running || app_->worker_active() || menu_state(*app_).busy) return false;
    return std::none_of(tools_.begin(), tools_.end(), [](const auto& item) {
        return item.second && (item.second->ui_.tutorial_visible || !item.second->ui_.overlays.empty());
    });
}

void MainWindow::begin_shutdown() {
    if (owner_ || quitting_) return;
    quitting_ = true;
    // Revoke pending login requests before tearing down windows or waiting for updates.
    if (app_) app_->shutdown();
}

LRESULT MainWindow::handle(UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_DESTROY) tutorial_.reset();
    if (tutorial_ && ((message == WM_SIZE && wparam == SIZE_MINIMIZED) ||
        ((message == WM_SHOWWINDOW || message == WM_ENABLE) && !wparam))) tutorial_->hide();
    if (message == WM_DESTROY || (message == WM_ENDSESSION && wparam)) begin_shutdown();
    if (message == WM_TIMER && wparam == tool_exit_timer) {
        if (owner_ && hiding_ && GetTickCount64() >= dismiss_after_) finish_tool_exit();
        return 0;
    }
    if (owner_ && hiding_) {
        if (message == WM_GETOBJECT) return 0;
        if (message == WM_NCHITTEST) return HTTRANSPARENT;
        if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if (message == WM_CLOSE || message == WM_SYSCOMMAND || message == CompactWindow::edits_message) return 0;
        if (message == WM_DISPLAYCHANGE || message == WM_DPICHANGED || message == WM_SETTINGCHANGE ||
            message == WM_THEMECHANGED || message == WM_DWMCOMPOSITIONCHANGED ||
            (message == WM_SIZE && wparam == SIZE_MINIMIZED)) finish_tool_exit();
    }
    if (message == CompactWindow::frame_message) {
        if (!compact_window_.take_frame(wparam)) return 0;
        if (compact_window_.tracking(CompactWindow::Track::popup)) advance_popup(popup_clock());
        if (compact_window_.animating()) handle(WM_TIMER, CompactWindow::animation_timer, 0);
        if (compact_window_.tracking(CompactWindow::Track::controls)) {
            if (scroll_.set) advance_scroll();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (signal_timer_armed_) handle(WM_TIMER, signal_timer_, 0);
        return 0;
    }
    if (message == kRemaskPassword) {
        if (wparam == presentation_ && app_ && !quitting_ && !ui_.show_password) request_rebuild();
        return 0;
    }
    if (message == CompactWindow::edits_message) {
        if (sheet_exit_ || compact_window_.revealing_tool() || scene_.dialog_in < 1 || !IsWindowVisible(hwnd_)) return 0;
        if (std::exchange(edits_waiting_, false)) {
            layout_edits();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    if (message == WM_TIMER && wparam == TrayPopup::timer) {
        advance_popup(popup_clock());
        return 0;
    }
    if (!owner_ && popup_.ready() && !popup_drawing_) {
        const bool dismiss = message == WM_DESTROY || (message == WM_ENDSESSION && wparam) ||
            (message == WM_SIZE && wparam == SIZE_MINIMIZED) || (message == WM_SHOWWINDOW && !wparam && !hiding_);
        const bool interrupt = dismiss || message == WM_DISPLAYCHANGE || message == WM_DPICHANGED ||
            message == WM_THEMECHANGED || message == WM_SETTINGCHANGE || message == WM_DWMCOMPOSITIONCHANGED ||
            message == WM_SYSCOLORCHANGE || (taskbar_created_ && message == taskbar_created_);
        const bool immediate = (message == WM_KEYDOWN && wparam != VK_ESCAPE) || message == WM_SYSKEYDOWN ||
            message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_NCLBUTTONDOWN ||
            message == WM_LBUTTONDBLCLK || message == WM_NCLBUTTONDBLCLK ||
            message == WM_MOUSEWHEEL || message == WM_POINTERDOWN ||
            (message == kMsgActivateWidget && wparam == presentation_ && !pending_activations_.empty()) ||
            (message == WM_COMMAND && !lparam && LOWORD(wparam) != kCmdOpen);
        if (interrupt || (tray_transition_.opening() && immediate)) {
            const bool deliver = interrupt || consistent_popup_press(message, lparam);
            finish_popup(!dismiss && ui_.anchored && IsWindowVisible(hwnd_) && !IsIconic(hwnd_));
            if (!deliver) return 0;
        } else if (message == WM_MOUSEMOVE) return 0;
    }
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN ||
        message == WM_NCLBUTTONDOWN || message == WM_MOUSEWHEEL || message == WM_POINTERDOWN || message == WM_THEMECHANGED ||
        message == WM_SETTINGCHANGE || (message == WM_SHOWWINDOW && !wparam)) {
        const bool escape = owner_ && ((message == WM_KEYDOWN && wparam == VK_ESCAPE) ||
            (message == WM_SYSKEYDOWN && wparam == VK_F4));
        const auto* hit = owner_ && message == WM_LBUTTONDOWN && compact_window_.revealing_tool() ?
            scene_.hit(GET_X_LPARAM(lparam) / host_scale(), GET_Y_LPARAM(lparam) / host_scale()) : nullptr;
        const bool caption_close = hit && hit->icon == "x" && hit->id.ends_with(".close");
        if (!(owner_ && hiding_) && !escape && !caption_close) {
            if (compact_window_.revealing_tool() && message != WM_SHOWWINDOW) finish_tool_reveal();
            else compact_window_.finish_reveal(hwnd_);
        }
    }
    if (!owner_ && !offline_smoke_ && !read_only_ && message >= 0xc000 && message == maintenance_message()) {
        bool exit = false;
        const auto reply = maintenance_reply(wparam, lparam, can_exit_for_maintenance(), exit);
        if (exit) {
            if (!InSendMessage() || !ReplyMessage(reply)) return 0;
            begin_shutdown();
            DestroyWindow(hwnd_);
        }
        return reply;
    }
    if (message == kClosePresentation) {
        if (wparam != presentation_ || !host_interactive()) return 0;
        message = WM_CLOSE;
    }
    const bool input = (message >= WM_MOUSEFIRST && message <= WM_MOUSELAST) ||
        (message >= WM_KEYFIRST && message <= WM_KEYLAST) || message == WM_POINTERDOWN ||
        message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONDBLCLK;
    if (input && !host_interactive()) return 0;
    if (sheet_exit_ && (message == WM_KEYDOWN || message == WM_POINTERDOWN ||
        message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK || message == WM_RBUTTONDOWN)) {
        sheet_exit_.reset();
        layout_edits();
        InvalidateRect(hwnd_, nullptr, FALSE);
        // 确认框尚在退场时，点击不能穿透到下方按钮。
        if (message != WM_KEYDOWN) return 0;
    }
    if (message == WM_LBUTTONDOWN || message == WM_NCLBUTTONDOWN || message == WM_POINTERDOWN ||
        (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE)) history_focus_pending_ = false;
    if (owner_ && (message == WM_NCLBUTTONDBLCLK ||
                   (message == WM_SYSCOMMAND && (wparam & 0xfff0) == SC_MAXIMIZE))) return 0;
    if (message == WM_SYSCOMMAND && ui_.anchored) {
        const auto op = wparam & 0xfff0;
        if (op == SC_MOVE || op == SC_SIZE || op == SC_MAXIMIZE) return 0;
    }
    if ((owner_ ? owner_->exit_prompt_ : exit_prompt_) &&
        (message == WM_CLOSE || (message == WM_SYSCOMMAND && (wparam & 0xfff0) == SC_CLOSE))) return 0;
    if (message == WM_MOUSELEAVE && !tracking_mouse_ && interaction_.hovered.empty() &&
        !signal_inside_ && !signal_down_ && !ui_.history_hover) return 0;
    if (message == WM_NCMOUSEMOVE || message == WM_MOUSELEAVE ||
        (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE)) {
        if (message == WM_MOUSELEAVE) tracking_mouse_ = false;
        if (!interaction_.hovered.empty()) {
            interaction_.hovered.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    if ((owner_ || app_) && handle_compact_message(message, wparam, lparam)) return 0;
    if (!owner_ && compact_window_.dragging()) {
        const bool up = message == WM_LBUTTONUP || message == WM_NCLBUTTONUP;
        if (message == WM_MOUSEMOVE || up) {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (message != WM_NCLBUTTONUP) ClientToScreen(hwnd_, &point);
            const auto start_dpi = dpi_;
            bool refit = false;
            const bool was_attached = ui_.anchored;
            std::optional<CompactWindow::Detach> first;
            // Prepare the new layout while Windows is still displaying the old
            // client. WM_SIZE can then paint before SetWindowPos returns.
            if (was_attached && !popup_.ready() && !tray_transition_.live() && !scene_dirty_ &&
                !visuals_paused() && visible_edits_.empty() && !ui_.auto_login_prompt &&
                !ui_.history_searching && ui_.overlays.empty() && !ui_.tutorial_visible &&
                !popup_drawing_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
                first = compact_window_.detach_client(hwnd_, point);
                if (first) {
                    const SIZE size = first->client;
                    // A synchronous paint during staging must still see the attached layout.
                    auto& staged = detach_client_.emplace();
                    staged.size = size;
                    staged.scene.layers = scene_.layers;
                    staged.scene.right_pane = scene_.right_pane;
                    staged.scene.compact_stations = scene_.compact_stations;
                    ui_.anchored = false;
                    build_scene(staged.scene, canvas_, *ctx_, size.cx * 96.f / dpi_, size.cy * 96.f / dpi_);
                    ui_.anchored = true;
                    if (control_motion_allowed()) {
                        detach_menu_.jump(0);
                        detach_menu_.go(1, motion_clock(), design::time::fast, Ease::css);
                    }
                }
            }
            const bool moved = compact_window_.move_pull(hwnd_, point, !was_attached, refit, first ? &*first : nullptr);
            detach_client_.reset();
            const bool fit_held = moved && refit;
            const bool changed = moved && was_attached;
            ui_.anchored = !moved;
            if (!moved) detach_menu_ = {};
            // Editable panels and cross-monitor moves use the final client metrics.
            if (changed && !first && control_motion_allowed() && !ui_.tutorial_visible && ui_.overlays.empty()) {
                detach_menu_.jump(0);
                detach_menu_.go(1, motion_clock(), design::time::fast, Ease::css);
            }
            if (up && !fit_held) compact_window_.end_pull(hwnd_, moved);
            const bool retire_projection = changed && (popup_.ready() || tray_transition_.live());
            if (changed) {
                end_presentation();
                if (retire_projection) finish_popup(false);
            }
            if (refit || up || dpi_ != start_dpi) rebuild();
            // Do not leave the attached image in the taller surface until the
            // input queue drains. Publish the new layout before notifying Explorer.
            if (refit && IsWindowVisible(hwnd_) && !IsIconic(hwnd_))
                RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME | RDW_ALLCHILDREN);
            if (changed && !retire_projection) finish_popup(false);
            if (up && fit_held) {
                compact_window_.end_pull(hwnd_, moved);
                update_popup_backdrop();
            }
            return 0;
        }
        if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE ||
            (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE) || (message == WM_KEYDOWN && wparam == VK_ESCAPE)) {
            compact_window_.end_pull(hwnd_, !ui_.anchored);
            rebuild();
            if (message == WM_KEYDOWN) return 0;
        }
    }
    if (!owner_ && wparam == HTCAPTION && !needs_wide_page(ui_)) {
        if (message == WM_NCLBUTTONDOWN && ui_.anchored) {
            dismiss_info();
            SetFocus(hwnd_);
            schedule_dismissal(false);
            // Include the caption in the first native sizing request, before
            // Windows applies the detached border and can present a short frame.
            const int content = scene_.layers.empty() ? static_cast<int>(std::ceil(height_dip()))
                                                      : compact_content_height(scene_, ui_, false);
            compact_window_.begin_pull(hwnd_, {GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)},
                                       content + compact_detach_inset(canvas_, scene_, width_dip()));
            return 0;
        }
        if (message == WM_NCLBUTTONDBLCLK) {
            toggle_panel_width();
            return 0;
        }
    }
    if (message == WM_NCHITTEST) {
        const auto native = DefWindowProcW(hwnd_, message, wparam, lparam);
        POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)}; ScreenToClient(hwnd_, &point);
        if (!IsZoomed(hwnd_) && !ui_.anchored) {
            RECT client{};
            GetClientRect(hwnd_, &client);
            const int edge = MulDiv(4, static_cast<int>(dpi_), 96);
            const bool left = point.x < edge, right = point.x >= client.right - edge;
            if (point.y < edge) return left ? HTTOPLEFT : right ? HTTOPRIGHT : HTTOP;
            if (point.y >= client.bottom - edge) return left ? HTBOTTOMLEFT : right ? HTBOTTOMRIGHT : HTBOTTOM;
            if (left || right) return left ? HTLEFT : HTRIGHT;
            if (native == HTLEFT || native == HTRIGHT || native == HTBOTTOM || native == HTBOTTOMLEFT ||
                native == HTBOTTOMRIGHT || native == HTTOPLEFT || native == HTTOPRIGHT) return native;
            if (point.y < MulDiv(4, static_cast<int>(dpi_), 96)) return HTTOP;
        }
        const float x = point.x * 96.0f / dpi_, y = point.y * 96.0f / dpi_;
        if (app_) {
            // Disabled modal navigation is still a control, never a drag surface.
            for (const auto& widget : scene_.widgets) if (!widget.scrolls && widget.layer == 0 && widget.focusable &&
                x >= widget.rect.left && x < widget.rect.right && y >= widget.rect.top && y < widget.rect.bottom) return HTCLIENT;
            if (scene_.hit(x, y) || scene_.field_at(x, y)) return HTCLIENT;
            if (y >= 0 && y < ui_.toolbar_height && ui_.overlays.empty()) return HTCAPTION;
        }
        return HTCLIENT;
    }
    if (message == WM_CAPTURECHANGED || message == WM_CANCELMODE ||
        (message == WM_ACTIVATE && LOWORD(wparam) == WA_INACTIVE) || (message == WM_SHOWWINDOW && !wparam))
        cancel_press();
    switch (message) {
        case WM_NCCALCSIZE:
            return CompactWindow::calculate_client(hwnd_, wparam, lparam);
        case WM_ENABLE:
            if (wparam && ui_.tutorial_visible) refresh_tutorial();
            if (!wparam) {
                pending_activations_.clear();
                cancel_signal();
                cancel_press();
                if (access_) access_->invalidate_nodes();
            }
            break;
        case WM_ACTIVATEAPP:
            // The foreground may leave a utility after the tray panel already lost activation.
            if (!owner_ && ui_.anchored) schedule_dismissal(!wparam);
            break;
        case WM_ACTIVATE:
            if (app_ && LOWORD(wparam) != WA_INACTIVE && !spin_timer_armed_ && !IsRectEmpty(&spin_damage_))
                update_visual_timers();
            if (LOWORD(wparam) == WA_INACTIVE && info_ && reinterpret_cast<HWND>(lparam) != info_->host_window()) dismiss_info();
            if (!owner_) {
                schedule_dismissal(false);
                if ((!offline_smoke_ || exercise_popup_) && ui_.anchored && LOWORD(wparam) == WA_INACTIVE && IsWindowVisible(hwnd_))
                    schedule_dismissal(true);
            }
            update_frame_margins(); break;
        case WM_DWMCOMPOSITIONCHANGED:
            backdrop_initialized_ = false;
            frame_height_px_ = 0;
            apply_window_frame(hwnd_, palette_);
            update_frame_margins();
            if (app_) rebuild();
            return 0;
        case WM_CREATE:
            return on_created() ? 0 : -1;
        case WM_ENTERSIZEMOVE:
            compact_window_.resize_started(hwnd_);
            break;
        case WM_EXITSIZEMOVE:
            compact_window_.resize_ended(hwnd_, !owner_ && (ui_.page == Page::records || ui_.advanced_network));
            rebuild();
            break;
        case WM_MOVE:
            if (app_) refresh_info();
            if (tutorial_ && ui_.tutorial_visible) refresh_tutorial(true);
            break;
        case WM_CONTEXTMENU: {
            if (owner_ || !host_interactive() || offline_smoke_ || !ui_.overlays.empty() || tray_.menu_open()) break;
            const auto* widget = scene_.find("home.refresh");
            if (!widget || !widget->enabled || widget->layer != scene_.top_layer()) break;
            const auto visible = visible_part(scene_, *widget);
            if (visible.left >= visible.right || visible.top >= visible.bottom) break;
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (point.x == -1 && point.y == -1) {
                if (interaction_.focused != widget->id || !action_target_ready(*widget)) break;
                point = {std::lround(visible.left * host_scale()), std::lround(visible.bottom * host_scale())};
                if (!ClientToScreen(hwnd_, &point)) break;
            } else {
                auto client = point;
                if (!ScreenToClient(hwnd_, &client) || scene_.hit(client.x / host_scale(), client.y / host_scale()) != widget) break;
            }
            schedule_dismissal(false);
            tray_.show_checks(hwnd_, menu_state(*app_), point.x, point.y);
            return 0;
        }
        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
        case WM_NCRBUTTONDOWN:
            dismiss_info();
            break;
        case WM_SIZE:
            if (popup_drawing_) return 0;
            if (wparam == SIZE_MINIMIZED) {
                restore_attached_ = !owner_ && ui_.anchored;
                if (!owner_) finish_popup(false);
                end_presentation();
                dismiss_info();
                compact_window_.stop_animation(hwnd_);
                stop_visual_timers();
                return 0;
            }
            if (offline_smoke_ && exercise_controls_) {
                const auto start = motion_clock();
                canvas_.resize(LOWORD(lparam), HIWORD(lparam));
                smoke_open_.resize_ms += (motion_clock() - start) * 1000;
            } else canvas_.resize(LOWORD(lparam), HIWORD(lparam));
            if (detach_client_ && compact_window_.placing() && compact_window_.dragging() &&
                detach_client_->size.cx == LOWORD(lparam) && detach_client_->size.cy == HIWORD(lparam) &&
                dpi_ == static_cast<float>(GetDpiForWindow(hwnd_)) && ui_.anchored && !popup_.ready()) {
                ui_.anchored = false;
                scene_ = std::move(detach_client_->scene);
                detach_client_.reset();
                canvas_.set_dirty_rect({}, false);
                paint_frame(false);
            }
            if (app_ && !compact_window_.placing()) {
                if (restore_attached_ && ui_.anchored && !IsIconic(hwnd_)) {
                    locate_tray_icon(0, NIN_KEYSELECT, true);
                    rebuild(true);
                    restore_attached_ = false;
                    start_popup(true);
                } else rebuild();
            }
            return 0;
        case WM_SHOWWINDOW:
            if (!wparam) {
                if (!canvas_.has_backdrop() && backdrop_requested_ != 1) backdrop_initialized_ = false;
                if (!hiding_) end_presentation();
                else if (owner_) {
                    KillTimer(hwnd_, tool_exit_timer);
                    hiding_ = false;
                }
                compact_window_.stop_animation(hwnd_);
                stop_visual_timers();
            }
            else if (app_ && scene_dirty_) rebuild(true);
            break;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lparam);
            const bool sheet = !owner_ && needs_wide_page(ui_);
            const int min_w = owner_ ? tool_size(ui_).cx : sheet ? 480 : CompactWindow::width;
            const int min_h = owner_ || sheet ? 240 : CompactWindow::min_height;
            const SIZE minimum = CompactWindow::outer_size(hwnd_, static_cast<UINT>(dpi_), min_w, min_h);
            info->ptMinTrackSize = {minimum.cx, minimum.cy};
            MONITORINFO monitor{}; monitor.cbSize = sizeof monitor;
            if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor)) {
                const int margin = 2 * MulDiv(CompactWindow::inset, static_cast<int>(dpi_), 96);
                info->ptMinTrackSize.x = std::min(info->ptMinTrackSize.x, std::max<LONG>(1, monitor.rcWork.right - monitor.rcWork.left - margin));
                info->ptMinTrackSize.y = std::min(info->ptMinTrackSize.y, std::max<LONG>(1, monitor.rcWork.bottom - monitor.rcWork.top - margin));
            }
            return 0;
        }
        case WM_DPICHANGED: {
            compact_window_.stop_animation(hwnd_);
            if (!owner_ && ui_.anchored && !compact_window_.dragging())
                locate_tray_icon(0, NIN_KEYSELECT, true);
            dpi_ = static_cast<float>(HIWORD(wparam));
            canvas_.set_dpi(dpi_);
            const RECT* suggested = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            if (app_) {
                apply_theme();
                if (!compact_window_.placing()) rebuild();
            }
            return 0;
        }
        case WM_PAINT: {
            if (visuals_paused()) {
                ValidateRect(hwnd_, nullptr);
                return 0;
            }
            PAINTSTRUCT ps;
            BeginPaint(hwnd_, &ps);
            canvas_.set_dirty_rect(ps.rcPaint, !IsRectEmpty(&spin_damage_) && EqualRect(&ps.rcPaint, &spin_damage_));
            const bool painted = paint_frame();
            EndPaint(hwnd_, &ps);
            if (painted && !IsRectEmpty(&ps.rcPaint) && popup_.covered()) popup_.native_painted();
            if (painted && paint_retry_ms_) {
                KillTimer(hwnd_, kTimerPaintRetry);
                paint_retry_ms_ = 0;
            } else if (!painted && app_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_)) {
                paint_retry_ms_ = std::clamp(paint_retry_ms_ * 2, 32u, 1000u);
                SetTimer(hwnd_, kTimerPaintRetry, paint_retry_ms_, nullptr);
            }
            if (painted && (occlusion_stopped_signal_ || (!spin_timer_armed_ && !IsRectEmpty(&spin_damage_))) &&
                !canvas_.occluded()) {
                occlusion_stopped_signal_ = false;
                update_visual_timers();
            }
            if (painted && !canvas_.partial_frame()) for (const auto& [id, edit] : edits_) {
                if (!visible_edits_.count(id) || !IsWindowVisible(edit)) continue;
                // Native EDIT areas are excluded from the parent's D2D paint. A newly shown
                // child can otherwise retain pixels from the previous page until its own
                // low-priority WM_PAINT runs. Repaint only those children after parent EndPaint;
                // UpdateWindow(edit) neither reenters parent WM_PAINT nor changes keyboard focus.
                InvalidateRect(edit, nullptr, TRUE);
                UpdateWindow(edit);
            }
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_MOUSEMOVE: {
            if (!tracking_mouse_) {
                TRACKMOUSEEVENT track{sizeof track, TME_LEAVE, hwnd_, 0};
                tracking_mouse_ = TrackMouseEvent(&track) != FALSE;
            }
            const float s = dpi_ / 96.0f;
            const Widget* w = scene_.hit(static_cast<float>(GET_X_LPARAM(lparam)) / s, static_cast<float>(GET_Y_LPARAM(lparam)) / s);
            const std::string id = w ? w->id : std::string();
            if (id != interaction_.hovered) {
                interaction_.hovered = id;
                InvalidateRect(hwnd_, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            return 0;
        case WM_SETCURSOR: {
            if (LOWORD(lparam) != HTCLIENT || reinterpret_cast<HWND>(wparam) != hwnd_) break;
            const auto position = GetMessagePos();
            POINT pt{GET_X_LPARAM(position), GET_Y_LPARAM(position)};
            if (!ScreenToClient(hwnd_, &pt)) break;
            const float x = pt.x / host_scale(), y = pt.y / host_scale();
            if (scene_.hit(x, y)) SetCursor(LoadCursorW(nullptr, IDC_HAND));
            else if (scene_.field_at(x, y)) SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
            else break;
            return TRUE;
        }
        case WM_LBUTTONDBLCLK: {
            auto rename = std::exchange(pending_network_rename_, {});
            if (rename && !in_action_ && !offline_smoke_ && GetFocus() == hwnd_ &&
                interaction_.pressed.empty()) {
                const auto* hit = scene_.hit(GET_X_LPARAM(lparam) / host_scale(), GET_Y_LPARAM(lparam) / host_scale());
                if (hit && hit->enabled && hit->id == interaction_.focused) {
                    const auto target = hit->id;
                    rename(*ctx_, target);
                    return 0;
                }
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            pending_network_rename_ = {};
            const float s = dpi_ / 96.0f;
            keyboard_cues_ = false;
            const Widget* w = scene_.hit(static_cast<float>(GET_X_LPARAM(lparam)) / s, static_cast<float>(GET_Y_LPARAM(lparam)) / s);
            if (w && w->anchor.starts_with("station.body.") && w->look.alpha < .8f) return 0;
            if (info_ && info_->visible() && (!w || w->id != info_anchor_)) info_->dismiss();
            if (w) {
                interaction_.pressed = w->id;
                SetCapture(hwnd_);
                if (GetCapture() != hwnd_) cancel_press();
            } else if (const auto* field = scene_.field_at(GET_X_LPARAM(lparam) / s, GET_Y_LPARAM(lparam) / s)) {
                const auto id = field->id;
                set_focus(id, false);
                const auto it = edits_.find(id);
                if (it == edits_.end() || GetFocus() != it->second) return 0;
                const auto edit = it->second;
                POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
                MapWindowPoints(hwnd_, edit, &pt, 1);
                RECT rect{};
                GetClientRect(edit, &rect);
                const auto pos = pt.x < 0 ? 0 : pt.x >= rect.right ? GetWindowTextLengthW(edit) :
                    LOWORD(SendMessageW(edit, EM_CHARFROMPOS, 0, MAKELPARAM(pt.x, rect.bottom / 2)));
                SendMessageW(edit, EM_SETSEL, pos, pos);
            } else {
                interaction_.focused.clear();
                if (GetFocus() != hwnd_) SetFocus(hwnd_);
            }
            InvalidateRect(hwnd_, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONUP: {
            if (interaction_.pressed.empty()) return 0;
            const float s = dpi_ / 96.0f;
            const auto* item = scene_.hit(GET_X_LPARAM(lparam) / s, GET_Y_LPARAM(lparam) / s);
            const bool click = item && item->id == interaction_.pressed && GetCapture() == hwnd_;
            const std::string pressed = interaction_.pressed;
            cancel_press();
            if (click && host_interactive()) {
                interaction_.focused = pressed;
                if (GetFocus() != hwnd_) SetFocus(hwnd_);
                auto rename = !offline_smoke_ && !in_action_ && ctx_
                    ? compact_network_first_click(*ctx_, pressed) : nullptr;
                activate(pressed);
                if (rename && host_interactive() && interaction_.focused == pressed)
                    pending_network_rename_ = std::move(rename);
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT p{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            ScreenToClient(hwnd_, &p);
            scroll_by(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast<float>(WHEEL_DELTA) * 56.0f, p.x * 96.0f / dpi_);
            return 0;
        }
        case WM_KEYDOWN:
            if (on_key(wparam, (lparam & (1LL << 30)) != 0)) return 0;
            break;
        case WM_COMMAND: {
            if (lparam && HIWORD(wparam) == EN_CHANGE) {
                on_edit_changed(reinterpret_cast<HWND>(lparam));
                return 0;
            }
            if (offline_smoke_) return 0;
            if (lparam || !app_ || quitting_ || exit_prompt_ || !IsWindowEnabled(hwnd_)) break;
            const UINT command = LOWORD(wparam);
            if (owner_) {
                if (command == kCmdQuit) PostMessageW(owner_->hwnd_, WM_COMMAND, command, 0);
                return 0;
            }
            if (command < kCmdOpen || command > kCmdMore || !IsWindowEnabled(hwnd_)) break;
            const auto state = menu_state(*app_);
            if (!tray_.accepts(command, state)) { update_tray(); return 0; }
            switch (command) {
                case kCmdOpen: show_from_shell(true, 0, NIN_KEYSELECT); return 0;
                case kCmdCheck:
                case kCmdFull: {
                    const auto shown = compact_status(*app_, state, status::present(status::input_from(state)),
                                                      AppController::wall_now(), ui_.declined_prompt(state, *app_));
                    compact_check(*ctx_, shown.revision, false, command == kCmdFull);
                    return 0;
                }
                case kCmdPause: app_->pause(); rebuild(); update_tray(); return 0;
                case kCmdResume: compact_resume(*ctx_); rebuild(); update_tray(); return 0;
                case kCmdHistory: navigate_compact("records", true); return 0;
                case kCmdDetails: navigate_compact("network", true); return 0;
                case kCmdSettings: open_overlay("settings"); return 0;
                case kCmdAbout: open_overlay("about"); return 0;
                case kCmdHelp: open_overlay("help"); return 0;
                case kCmdUpdates: open_overlay("checkUpdates"); return 0;
                case kCmdMore:
                    if (!IsWindowVisible(hwnd_) || IsIconic(hwnd_)) show_from_shell(true, 0, NIN_KEYSELECT);
                    open_overlay("more");
                    return 0;
                case kCmdQuit: {
                    if (exit_prompt_) return 0;
                    if (has_open_work()) {
                        ExitDialogScope lock(*this);
                        confirm_dialog(hwnd_, {T("fluent.dialog.wait"), T("tray.finishWork"), {}});
                        return 0;
                    }
                    const bool draft = has_unsaved_input();
                    const bool submitted = state.status == EngineStatus::loggingIn || state.status == EngineStatus::verifying;
                    const bool preview = app_->proxy_config_preview().ready;
                    if (draft || submitted || preview) {
                        const auto before = app_->draft_revision();
                        std::wstring prompt;
                        const auto append = [&](const char* key) {
                            if (!prompt.empty()) prompt += L"\n";
                            prompt += T(key);
                        };
                        if (submitted) append("tray.busyExit");
                        if (draft) append("tray.unsavedExit");
                        if (preview) append("tray.unsavedProxy");
                        bool leave = false;
                        {
                            ExitDialogScope lock(*this);
                            leave = confirm_dialog(hwnd_, {T("fluent.dialog.quit"), prompt, T("fluent.dialog.quitGo")});
                        }
                        const auto current = app_->snapshot();
                        if (!leave || has_open_work() || before != app_->draft_revision() ||
                            (!draft && has_unsaved_input()) || (!preview && app_->proxy_config_preview().ready) ||
                            (current.busy && (!submitted || current.epoch != state.epoch ||
                             current.generation != state.generation || current.current_attempt_at != state.current_attempt_at)))
                            return 0;
                    }
                    begin_shutdown();
                    DestroyWindow(hwnd_);
                    return 0;
                }
                default: break;
            }
            break;
        }
        case WM_CTLCOLORSTATIC:
            if (edit_id(reinterpret_cast<HWND>(lparam)).empty()) break;
            [[fallthrough]];
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wparam);
            const auto edit = reinterpret_cast<HWND>(lparam);
            const auto* field = scene_.find(edit_id(edit));
            COLORREF background = to_colorref(palette_.surface);
            if (field && field->compact && !palette_.high_contrast) {
                const bool active = GetFocus() == edit && IsWindowEnabled(edit);
                const auto fill = canvas_.has_backdrop() ?
                    (active ? palette_.glass_field_focus : palette_.glass_field) :
                    design::field_background(palette_.dark ? design::kDark : design::kLight, active);
                background = RGB(fill >> 24, fill >> 16, fill >> 8);
            }
            SetTextColor(dc, to_colorref(IsWindowEnabled(edit) ? palette_.text_primary : palette_.text_tertiary));
            SetBkColor(dc, background);
            SetDCBrushColor(dc, background);
            return reinterpret_cast<LRESULT>(GetStockObject(DC_BRUSH));
        }
        case WM_TIMER:
            if (wparam == kTimerRenderer) {
                KillTimer(hwnd_, kTimerRenderer);
                if (!owner_ && !quitting_ && !IsWindowVisible(hwnd_) && popup_motion_allowed())
                    popup_.warm_up(hwnd_, canvas_, palette_);
                return 0;
            }
            if (wparam == kTimerPaintRetry) {
                KillTimer(hwnd_, kTimerPaintRetry);
                if (paint_retry_ms_ && !visuals_paused() && IsWindowVisible(hwnd_) && !IsIconic(hwnd_))
                    InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            if (wparam == kTimerHistory) {
                KillTimer(hwnd_, kTimerHistory);
                history_deadline_.reset();
                if (host_interactive() && ui_.was_showing_history) request_rebuild();
                return 0;
            }
            if (wparam == kTimerExpiry) {
                KillTimer(hwnd_, kTimerExpiry);
                refresh_windows();
                return 0;
            }
            if (wparam == Tray::timer) {
                if (!popup_.ready() || !tray_.ready()) tray_.tick();
                return 0;
            }
            if (wparam >= 0x6000 && wparam <= 0xefff) {
                if (signal_timer_armed_ && wparam == signal_timer_ &&
                    !canvas_.tick_motion(hwnd_, occlusion_stopped_signal_)) {
                    stop_signal_timer();
                }
                return 0;
            }
            if (wparam == CompactWindow::animation_timer) {
                const bool resizing = compact_window_.resizing();
                const bool entering = compact_window_.revealing_tool();
                const bool advanced = compact_window_.animate(hwnd_);
                if (owner_ && hiding_ && (!advanced || !compact_window_.exiting_tool() || compact_window_.alpha() <= 0)) {
                    finish_tool_exit();
                    return 0;
                }
                if (!advanced || scene_.layers.empty()) return 0;
                if (entering && !compact_window_.revealing_tool() && edits_waiting_) layout_edits();
                InvalidateRect(hwnd_, nullptr, FALSE);
                if (!resizing) return 0;
                const float next = height_dip();
                auto& page = scene_.layers.front();
                if (scene_.crosses_header_boundary(page.viewport.bottom + scene_.compact_footer_height, next)) {
                    rebuild();
                    return 0;
                }
                page.viewport.bottom = std::max(page.viewport.top, next - scene_.compact_footer_height);
                if (scene_.right_pane) scene_.right_pane->viewport.bottom = page.viewport.bottom;
                fit_compact_station_group(scene_, next, compact_window_.resizing());
                scene_.clamp_scroll(0);
                if (!visible_edits_.empty() && !(edits_waiting_ && control_motion_.turning() && GetFocus() == hwnd_))
                    layout_edits();
                if (!compact_window_.resizing()) {
                    focus_history_search();
                    rebuild_tooltips();
                    if (access_) access_->structure_changed();
                    refresh_info();
                }
                return 0;
            }
            if (wparam == CompactWindow::dismissal_timer) {
                dismiss_if_outside(GetTickCount64(), GetAsyncKeyState(VK_LBUTTON) < 0, GetForegroundWindow());
                return 0;
            }
            if (offline_smoke_ && wparam == 20) {
                smoke_result_.failure = "timeout"; smoke_step(); return 0;
            }
            if (wparam == kTimerSpin) {
                if (!spin_timer_armed_) return 0;
                if (!IsWindowVisible(hwnd_) || IsIconic(hwnd_)) { update_visual_timers(); return 0; }
                if (visuals_paused() || reduce_motion_ || palette_.high_contrast || limit_motion()) {
                    update_visual_timers();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                if (canvas_.occluded()) {
                    KillTimer(hwnd_, kTimerSpin);
                    spin_timer_armed_ = false;
                    return 0;
                }
                if (paint_retry_ms_) return 0;
                spin_ = std::fmod(spin_ + 18.0f, 360.0f);
                InvalidateRect(hwnd_, &spin_damage_, FALSE);
                return 0;
            }
            if (wparam == kTimerFeedback) {
                KillTimer(hwnd_, kTimerFeedback);
                ui_.copied.clear();
                rebuild();
                return 0;
            }
            if (wparam == kTimerUiClock) {
                if (!clock_timer_armed_) return 0;
                if (visuals_paused() || !IsWindowVisible(hwnd_) || IsIconic(hwnd_) || !shows_countdown())
                    update_visual_timers();
                else request_rebuild();
                return 0;
            }
            if (app_ && !owner_) app_->on_timer(wparam);
            if (wparam == kTimerWiFi) return 0; // Actual recovery/status changes post kMsgChanged.
            rebuild();
            update_tray();
            return 0;
        case WM_WTSSESSION_CHANGE:
            if (session_watch_) {
                if (wparam == WTS_SESSION_LOCK || wparam == WTS_SESSION_UNLOCK)
                    set_visual_pause(VisualPause::locked, wparam == WTS_SESSION_LOCK);
                else if (wparam == WTS_CONSOLE_DISCONNECT || wparam == WTS_REMOTE_DISCONNECT)
                    set_visual_pause(VisualPause::detached, true);
                else if (wparam == WTS_CONSOLE_CONNECT || wparam == WTS_REMOTE_CONNECT)
                    set_visual_pause(VisualPause::detached, false);
            }
            return 0;
        case WM_POWERBROADCAST:
            if (wparam == PBT_POWERSETTINGCHANGE) {
                const auto* setting = reinterpret_cast<const POWERBROADCAST_SETTING*>(lparam);
                if (display_watch_ && setting && setting->PowerSetting == GUID_SESSION_DISPLAY_STATUS &&
                    setting->DataLength == sizeof(DWORD)) {
                    DWORD state = 0;
                    std::memcpy(&state, setting->Data, sizeof(state));
                    set_visual_pause(VisualPause::display, state == PowerMonitorOff);
                }
            } else if (app_ && !owner_) {
                if (wparam == PBT_APMSUSPEND) {
                    set_visual_pause(VisualPause::sleeping, true);
                    dismiss_info();
                    app_->on_suspend();
                } else if (wparam == PBT_APMRESUMEAUTOMATIC || wparam == PBT_APMRESUMESUSPEND) {
                    app_->on_resume();
                    set_visual_pause(VisualPause::sleeping, false);
                } else rebuild();
            }
            return TRUE;
        case WM_TIMECHANGE:
            if (history_deadline_) {
                KillTimer(hwnd_, kTimerHistory);
                history_deadline_.reset();
            }
            if (app_ && !owner_) refresh_windows();
            break;
        case WM_SETTINGCHANGE:
        case WM_DISPLAYCHANGE:
        case WM_THEMECHANGED:
        case WM_SYSCOLORCHANGE:
            if (app_) {
                if (!owner_ && ui_.anchored && (message == WM_DISPLAYCHANGE || message == WM_SETTINGCHANGE))
                    locate_tray_icon(0, NIN_KEYSELECT, true);
                apply_theme();
                rebuild();
                update_tray();
            }
            break;
        case WM_GETOBJECT:
            if (access_) {
                const LRESULT result = access_->on_get_object(wparam, lparam);
                if (result) return result;
            }
            break;
        case WM_CLOSE:
            dismiss_info();
            if (offline_smoke_) { smoke_result_.failure = "closedEarly"; smoke_step(); return 0; }
            if (!quitting_) {
                hide_to_tray();
                return 0;
            }
            break;
        case WM_QUERYENDSESSION:
            return TRUE;
        case WM_ENDSESSION:
            return 0;
        case WM_DESTROY:
            stop_popup_clock();
            stop_signal_timer();
            popup_.reset();
            tools_.clear();
            updates_.reset();
            compact_window_.stop_animation(hwnd_);
            dismiss_info();
            info_.reset();
            tray_.remove();
            if (power_) {
                UnregisterSuspendResumeNotification(power_);
                power_ = nullptr;
            }
            if (access_) access_->disconnect();
            if (app_) smoke_result_.fake_auth_passed = app_->fake_auth_passed();
            smoke_result_.clean_shutdown = true;
            KillTimer(hwnd_, 20);
            PostQuitMessage(exit_code_);
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            break;
        default:
            if (offline_smoke_ && !owner_ && message == WM_APP + 10) { smoke_step(); return 0; }
            if (message == kMsgChanged && app_) {
                if (owner_) return 0;
                app_->on_changed();
                refresh_windows();
                return 0;
            }
            if (message == kMsgNetwork && app_ && !owner_) {
                app_->on_network_signal();
                return 0;
            }
            if (message == kMsgActivateWidget) {
                if (wparam != presentation_) return 0;
                while (wparam == presentation_ && !pending_activations_.empty()) {
                    const std::string id = pending_activations_.front();
                    pending_activations_.pop_front();
                    activate(id);
                }
                return 0;
            }
            if (message == kMsgTray && app_ && !owner_) {
                const UINT event = LOWORD(lparam);
                if (offline_smoke_ && event != NIN_SELECT && event != NIN_KEYSELECT && event != WM_LBUTTONUP) return 0;
                if (tray_.menu_open() || !IsWindowEnabled(hwnd_) || quitting_ || exit_prompt_) return 0;
                if (tray_.select(event)) {
                    schedule_dismissal(false);
                    if (tray_guide() && event != NIN_BALLOONUSERCLICK && ui_.overlays.empty()) {
                        ui_.anchored = locate_tray_icon(wparam, event);
                        show_tutorial_step(guide_step("panel"));
                        return 0;
                    }
                    if (event != NIN_BALLOONUSERCLICK && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) &&
                        ui_.anchored && !needs_wide_page(ui_)) {
                        hide_to_tray();
                    } else {
                        show_from_shell(true, wparam, event);
                    }
                } else if (event == WM_CONTEXTMENU || (!tray_.version4() && event == WM_RBUTTONUP)) {
                    schedule_dismissal(false);
                    RECT icon{};
                    const POINT point = tray_.icon_rect(icon)
                        ? POINT{(icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2}
                        : tray_fallback(tray_, wparam, event);
                    const bool visible = IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && !ui_.auto_login_prompt &&
                                         ui_.overlays.empty() && !ui_.tutorial_visible;
                    if (const auto origin = tray_.show_menu(hwnd_, menu_state(*app_), point.x, point.y,
                        visible && ui_.was_showing_history, visible && ui_.was_showing_details)) menu_login(*origin);
                    if (ui_.anchored && IsWindow(hwnd_) && !CompactWindow::same_app(GetForegroundWindow()))
                        schedule_dismissal(true);
                }
                return 0;
            }
            if (!owner_ && message == win::SingleInstance::activation_message()) {
                if (quitting_ || tray_.menu_open()) return 0;
                if (exit_prompt_ || !IsWindowEnabled(hwnd_)) {
                    const auto popup = GetLastActivePopup(hwnd_);
                    if (popup != hwnd_ && IsWindowVisible(popup) && IsWindowEnabled(popup)) SetForegroundWindow(popup);
                    return 0;
                }
                show_from_shell(true);
                return 0;
            }
            if (!owner_ && !offline_smoke_ && taskbar_created_ != 0 && message == taskbar_created_) {
                tray_.add(hwnd_, instance_);
                if (ui_.anchored) { locate_tray_icon(0, NIN_KEYSELECT, true); rebuild(); }
                else if (tray_guide()) refresh_tutorial();
                update_tray();
                return 0;
            }
            break;
    }
    return DefWindowProcW(hwnd_, message, wparam, lparam);
}

}  // namespace szu::app
