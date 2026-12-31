#include "main_window.hpp"
#include "window_frame.hpp"

#include <algorithm>
#include <cmath>

namespace szu::app {

MainWindow* MainWindow::current_tutorial() {
    auto& main = owner_ ? *owner_ : *this;
    if (main.ui_.tutorial_visible) return &main;
    auto it = main.tools_.find("settings");
    if (it != main.tools_.end() && it->second && it->second->ui_.tutorial_visible) return it->second.get();
    return nullptr;
}

bool MainWindow::tray_guide() const {
    return !owner_ && ui_.tutorial_visible && guide_name(ui_.tutorial_step) == "welcome";
}

RECT MainWindow::guide_tray_anchor() {
    RECT icon{};
    if (!offline_smoke_ && tray_.icon_rect(icon)) return icon;
    // Folded icons have no individual shell bounds. Point to the notification
    // area instead of using the cursor over the settings button.
    MONITORINFO screen{sizeof screen};
    if (!GetMonitorInfoW(MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY), &screen)) return {};
    const auto work = screen.rcWork;
    const auto display = screen.rcMonitor;
    const LONG inset = std::min<LONG>((work.right - work.left) / 2, MulDiv(116, GetDpiForSystem(), 96));
    LONG x = work.right - inset, y = std::min(work.bottom, display.bottom - 1);
    if (work.top > display.top && work.bottom == display.bottom) y = work.top - 1;
    else if (work.bottom == display.bottom && (work.right < display.right || work.left > display.left)) {
        x = work.right < display.right ? work.right : work.left - 1;
        y = work.bottom - std::min<LONG>(inset, (work.bottom - work.top) / 2);
    }
    return {x, y, x + 1, y + 1};
}

void MainWindow::show_tray_guide(bool focus) {
    if (quitting_ || visuals_paused() || !IsWindowEnabled(hwnd_) || !ui_.overlays.empty()) return;
    const RECT anchor = guide_tray_anchor();
    if (!tutorial_) tutorial_ = std::make_unique<TutorialNote>(*ctx_);
    if (IsRectEmpty(&anchor) || !tutorial_->show(anchor, palette_, float(GetDpiForSystem()),
            canvas_.text_rendering_info().text_scale, false, transparency_allowed_)) {
        // A failed callout must not strand a hidden owner in tutorial mode.
        finish_tutorial();
        if (!offline_smoke_ && !tray_.ready()) present_window(true);
        return;
    }
    if (focus) {
        if (!offline_smoke_) SetForegroundWindow(tutorial_->host_window());
        if (keyboard_cues_) tutorial_->focus_next();
    }
}

void MainWindow::anchor_guide_panel() {
    if (ui_.anchored) return;
    if (!locate_tray_icon(0, 0)) {
        const auto icon = guide_tray_anchor();
        if (IsRectEmpty(&icon)) return;
        compact_window_.anchor({(icon.left + icon.right) / 2, (icon.top + icon.bottom) / 2}, {});
    }
    ui_.anchored = true;
}

void MainWindow::show_tutorial_step(int step) {
    auto& main = owner_ ? *owner_ : *this;
    if (!ui_.tutorial_visible || main.quitting_ || !ui_.overlays.empty() || !IsWindowEnabled(hwnd_)) return;
    auto* next = tutorial_settings_tab(step) < 0 ? &main : main.ensure_tool("settings");
    if (!next || !next->ui_.overlays.empty() || !IsWindowEnabled(next->hwnd_)) {
        finish_tutorial();
        return;
    }
    const auto entered = ui_.tutorial_step == step ? ui_.tutorial_entered_at : AppController::wall_now();
    dismiss_info();
    if (this != next) {
        if (tutorial_) tutorial_->hide();
        ui_.tutorial_visible = ui_.show_password = false;
        if (owner_) {
            tool_return_ = {};
            close_tool();
        } else {
            ui_.home_form_suspended = true;
            hide_to_tray();
        }
    }
    next->ui_.tutorial_visible = true;
    next->ui_.tutorial_step = step;
    next->ui_.tutorial_entered_at = entered;
    if (next == &main && !main.tray_guide() && (owner_ || guide_name(step) == "panel"))
        main.anchor_guide_panel();
    next->ui_.home_form_offered = true;
    next->keyboard_cues_ = keyboard_cues_;
    next->interaction_ = {};
    next->scroll_ = {};
    next->restore_focus_.clear();
    if (next->owner_) next->sync_updates();
    prepare_tutorial_page(*next->ctx_);
    if (next->tray_guide()) {
        if (next->tutorial_) next->tutorial_->hide();
        next->end_presentation();
        if (IsWindowVisible(next->hwnd_)) ShowWindow(next->hwnd_, SW_HIDE);
        next->ui_.anchored = false;
        next->restore_attached_ = false;
        next->finish_popup(false);
        next->compact_window_.reset(next->hwnd_);
        set_tray_frame(next->hwnd_, false, next->palette_.high_contrast);
        next->clear_account_edits();
        return next->show_tray_guide(true);
    }
    if (next->tutorial_ && next->tutorial_->step_ == guide_step("welcome")) next->tutorial_->hide();
    next->present_window(true);
    if (next->ui_.settings_edit_account && next->scene_.find("account.account"))
        next->set_focus("account.account", true);
    next->refresh_tutorial(true);
}

void MainWindow::finish_tutorial(bool completed) {
    if (!ui_.tutorial_visible) return;
    ui_.tutorial_visible = ui_.show_password = false;
    if (tutorial_) tutorial_->hide();
    if (app_->settings().tutorial == "none") app_->set_tutorial("skipped");
    interaction_ = {};
    ui_.home_focus.clear();
    if (owner_) {
        tool_return_ = {};
        close_tool();
        // 只有本次点了“开始使用”才打开浮窗。重看时不能按上次的完成记录判断。
        if (completed && !owner_->quitting_) {
            owner_->anchor_guide_panel();
            owner_->present_window(true);
        }
    } else {
        ui_.auto_login_prompt = ui_.advanced_network = false;
        ui_.page = Page::connection;
        restore_focus_ = "compact.more";
        request_rebuild();
    }
}

void MainWindow::refresh_tutorial(bool move_only) {
    if (tray_guide() && !IsWindowVisible(hwnd_)) return show_tray_guide(false);
    if (!ui_.tutorial_visible || !ui_.overlays.empty() || !host_interactive() || (popup_.ready() && tray_transition_.live())) {
        if (tutorial_ && !scene_dirty_) tutorial_->hide();
        return;
    }
    if (!tutorial_) tutorial_ = std::make_unique<TutorialNote>(*ctx_);
    D2D1_RECT_F r{8, 12, width_dip() - 8, 32};
    if (const auto* target = scene_.find("tutorial.target")) {
        r = scene_.visible_rect(*target);
        if (target->scrolls) {
            const auto view = scene_.viewport(*target);
            if (view.bottom > view.top + 1) {
                r.top = std::clamp(r.top, view.top, view.bottom - 1);
                r.bottom = std::clamp(r.bottom, r.top + 1, view.bottom);
            }
        }
    }
    const auto scale = host_scale();
    RECT anchor{LONG(std::floor(r.left * scale)), LONG(std::floor(r.top * scale)),
                LONG(std::ceil(r.right * scale)), LONG(std::ceil(r.bottom * scale))};
    MapWindowPoints(hwnd_, nullptr, reinterpret_cast<POINT*>(&anchor), 2);
    if (!tutorial_->show(anchor, palette_, dpi_, canvas_.text_rendering_info().text_scale, move_only, transparency_allowed_))
        tutorial_->hide();
}

}  // namespace szu::app
