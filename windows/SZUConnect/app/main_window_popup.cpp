#include "main_window.hpp"
#include "window_frame.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <utility>

namespace szu::app {
namespace {
bool transparency_requested() {
    DWORD value = 0;
    DWORD bytes = sizeof value;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                        L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &value, &bytes) == ERROR_SUCCESS && value;
}
}  // namespace

void MainWindow::update_popup_backdrop() {
    if (!ui_.compact || !hwnd_ || popup_drawing_) return;
    if (!owner_) set_tray_frame(hwnd_, ui_.anchored, palette_.high_contrast);
    constexpr DWORD system_backdrop_type = 38;
    constexpr int transient_window = 3, main_window = 2, none = 1;
    const bool keep_glass = !owner_;
    const bool opaque_editor = native_edit_fallback_ && std::any_of(scene_.widgets.begin(), scene_.widgets.end(),
        [this](const Widget& item) { return item.kind == Kind::field && item.layer == scene_.top_layer(); });
    const int requested = palette_.high_contrast || !transparency_allowed_ || opaque_editor ? none :
                          keep_glass ? transient_window : main_window;
    if (backdrop_requested_ == requested && backdrop_initialized_) return;
    if (requested != none && backdrop_initialized_ && untinted_blur_ && canvas_.has_backdrop()) {
        backdrop_requested_ = requested;
        return;
    }
    backdrop_requested_ = requested;
    backdrop_initialized_ = true;
    const auto set = [this](int value) {
        return SUCCEEDED(DwmSetWindowAttribute(hwnd_, system_backdrop_type, &value, sizeof value));
    };
    const MARGINS glass{-1, -1, -1, -1};
    if (std::exchange(untinted_blur_, false)) set_panel_blur(hwnd_, false);
    const bool blur = requested != none && set(none) && set_panel_blur(hwnd_, true);
    const bool applied = requested != none && (blur || set(requested)) &&
        SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &glass)) &&
        canvas_.use_backdrop(true);
    untinted_blur_ = applied && blur;
    if (!applied) {
        if (blur) set_panel_blur(hwnd_, false);
        set(none);
        canvas_.use_backdrop(false);
    }
    frame_height_px_ = applied ? -1 : 0;
    update_frame_margins();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

bool MainWindow::popup_motion_allowed() const {
    return !palette_.high_contrast && !reduce_motion_ && !visuals_paused() &&
           (offline_smoke_ ? exercise_popup_ : !limit_motion());
}

bool MainWindow::can_animate_popup() const {
    if (!ui_.compact || !ui_.anchored || owner_ || !app_ || quitting_ || !visible_edits_.empty() ||
        ui_.auto_login_prompt || ui_.show_password || !ui_.overlays.empty() ||
        ui_.history_searching || composing_ || compact_window_.dragging() || IsIconic(hwnd_) ||
        exit_prompt_ || !scene_.signal_input || scene_dirty_) return false;
    return popup_motion_allowed();
}

double MainWindow::popup_clock() const {
    return exercise_popup_ && !exercise_controls_ ? popup_test_time_ : motion_clock();
}

// Dispatch only if the animated and settled positions hit the same action.
bool MainWindow::consistent_popup_press(UINT message, LPARAM data) const {
    const bool pointer = message == WM_POINTERDOWN;
    if (pointer && tray_transition_.progress().expand < .9) return false;
    if (!pointer && message != WM_LBUTTONDOWN && message != WM_RBUTTONDOWN && message != WM_NCLBUTTONDOWN &&
        message != WM_NCLBUTTONDBLCLK && message != WM_LBUTTONDBLCLK) return true;
    if (popup_generation_ != content_generation_) return false;
    const bool nonclient = message == WM_NCLBUTTONDOWN || message == WM_NCLBUTTONDBLCLK;
    POINT pt{GET_X_LPARAM(data), GET_Y_LPARAM(data)};
    if ((nonclient || pointer) && !ScreenToClient(hwnd_, &pt)) return false;
    const auto projected = popup_.project_hit(pt, tray_transition_.progress());
    if (!projected) return false;
    const float x = pt.x / host_scale(), y = pt.y / host_scale();
    const float u = projected->x, v = projected->y;
    const auto* actual = scene_.hit(x, y);
    const auto* shown = scene_.hit(u, v);
    if (nonclient) return !actual && !shown && y >= 0 && v >= 0 && y < ui_.toolbar_height && v < ui_.toolbar_height;
    if (!actual || actual != shown) return false;
    // The signal and history marks use the exact pointer location.
    return actual->id != "home.signal" || (std::abs(x - u) < .5f && std::abs(y - v) < .5f);
}

void MainWindow::finish_popup(bool expanded) {
    if (popup_drawing_ || owner_) return;
    popup_drawing_ = true;
    tray_transition_.aim(expanded, popup_clock(), true);
    const bool already_visible = popup_.handed_off() && popup_.layer_alpha() == 0;
    popup_.reveal();
    if (expanded && !hiding_ && ui_.anchored)
        set_tray_frame(hwnd_, true, palette_.high_contrast);
    if (expanded && app_ && !hiding_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) && !visuals_paused()) {
        if (popup_.ready() && !offline_smoke_) canvas_.update_motion(scene_, true, true);
        update_visual_timers();
        if (!already_visible) {
            RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME | RDW_ALLCHILDREN);
        }
    }
    popup_.reset();
    tray_.set_collapse(expanded ? 1. : 0., tray_edge_, true);
    // The last clock subscriber may wait for the compositor. Retire the layer first.
    stop_popup_clock();
    popup_drawing_ = false;
    if (expanded && ui_.tutorial_visible) refresh_tutorial();
    if (!expanded && !hiding_ && !IsWindowVisible(hwnd_)) schedule_renderer();
    if (std::exchange(popup_refit_, false) && expanded && ui_.anchored && app_ && !hiding_ &&
        !quitting_ && !scene_dirty_ && !visuals_paused() && IsWindowVisible(hwnd_) && !IsIconic(hwnd_))
        fit_compact_window();
}

void MainWindow::advance_popup(double now) {
    if (popup_drawing_ || !popup_.ready()) return;
    const bool opening = tray_transition_.opening();
    const bool timed = offline_smoke_ && exercise_controls_;
    if (timed) smoke_frame_ = {now, now, now};
    tray_transition_.step(now);
    if (!tray_transition_.live() || !popup_motion_allowed() ||
        (opening && (!IsWindowVisible(hwnd_) || !ui_.anchored || IsIconic(hwnd_)))) {
        finish_popup(opening && ui_.anchored && IsWindowVisible(hwnd_) && !IsIconic(hwnd_));
        if (timed) smoke_frame_.end = motion_clock();
        return;
    }
    popup_drawing_ = true;
    const auto progress = tray_transition_.progress();
    const auto backdrop = untinted_blur_ ? tray_transition_.backdrop() : progress;
    // Prepare content after the glyph starts moving and before text fades in.
    const bool compose = opening && popup_.needs_content() && progress.expand >= .045;
    auto* trace = offline_smoke_ && exercise_popup_ ? &smoke_open_.layer : nullptr;
    const bool ready = (!compose || popup_.prepare_content(scene_, palette_, dpi_,
        canvas_.text_rendering_info().text_scale, spin_, canvas_)) && popup_.show_frame(progress, opening, backdrop, trace);
    if (timed) {
        smoke_frame_.painted = motion_clock();
        // Measure the synchronous activation frame separately from queued ticks.
        if (ready && opening && smoke_open_.aligned && !smoke_open_.ready) {
            smoke_open_.direct = smoke_frame_.painted;
            smoke_open_.direct_extent = progress.expand;
        }
    }
    if (ready) tray_.set_collapse(progress.expand, tray_edge_);
    popup_drawing_ = false;
    if (!ready) finish_popup(opening);
    if (timed) smoke_frame_.end = motion_clock();
}

void MainWindow::start_popup(bool opening, std::optional<double> launch) {
    if (owner_ || !ui_.compact || popup_drawing_) return;
    const auto layout = ui_.anchored ? compact_window_.tray_layout(hwnd_) : std::nullopt;
    if (layout) tray_edge_ = static_cast<UINT>(layout->edge);
    const bool animated = layout && can_animate_popup();
    if (!animated) {
        finish_popup(opening && layout.has_value());
        return;
    }
    if (!start_popup_clock()) {
        finish_popup(opening);
        return;
    }
    if (offline_smoke_ && exercise_controls_) smoke_open_.clock = motion_clock();
    const auto spin = spin_;
    stop_visual_timers();
    compact_window_.stop_animation(hwnd_);
    bool reuse = popup_generation_ == content_generation_ && popup_.matches(hwnd_, *layout, scene_);
    if (!reuse && opening && popup_.ready() && tray_transition_.live() && !tray_transition_.opening() &&
        !IsWindowVisible(hwnd_) && ui_.page == closing_page_ && ui_.advanced_network == closing_details_) {
        // Refresh stale content without restarting the closing animation.
        popup_drawing_ = true;
        reuse = popup_.refresh(hwnd_, *layout, scene_, palette_, taskbar_dark_, dpi_,
                               canvas_.text_rendering_info().text_scale, spin, tray_transition_.progress(), &canvas_);
        popup_drawing_ = false;
    }
    if (!reuse) {
        if (popup_.ready()) finish_popup(!opening);
        const auto font = canvas_.text_rendering_info();
        auto mark = tray_.mark();
        const bool from_icon = opening && tray_transition_.progress() == motion::TrayProgress{};
        if (!popup_.prepare(hwnd_, *layout, scene_, palette_, std::move(mark),
                            taskbar_dark_, dpi_, font.text_scale, spin, canvas_.has_backdrop(), &canvas_, from_icon)) {
            finish_popup(opening);
            return;
        }
    }
    if (offline_smoke_ && exercise_controls_) smoke_open_.prepare = motion_clock();
    popup_generation_ = content_generation_;
    tray_transition_.aim_presented(opening, popup_clock());
    if (!tray_transition_.live() || !start_popup_clock()) {
        finish_popup(opening);
        return;
    }
    if (opening && !IsWindowVisible(hwnd_)) {
        // Clear before clipping so a reversal cannot expose stale pixels.
        const auto prepare_client = [this]() {
            canvas_.set_dirty_rect({}, false);
            if (!canvas_.begin()) return false;
            canvas_.clear({});
            return canvas_.end();
        };
        if (!prepare_client() && !prepare_client()) {
            finish_popup(true);
            return;
        }
        if (offline_smoke_ && !popup_.covered()) ++smoke_clear_before_cover_;
    }
    if (offline_smoke_ && exercise_controls_) smoke_open_.clear = motion_clock();
    popup_drawing_ = true;
    // Include preparation time in the first pose and keep the host masked until paint.
    const auto sampled = popup_clock();
    if (launch) tray_transition_.prime_opening(*launch, sampled);
    const auto progress = tray_transition_.progress();
    auto* timing = offline_smoke_ && exercise_popup_ ? &smoke_open_.layer : nullptr;
    if (timing) *timing = {};
    const bool ready = popup_.show_frame(progress, opening, {}, timing);
    if (ready) tray_.set_collapse(progress.expand, tray_edge_);
    popup_drawing_ = false;
    if (ready && launch) tray_transition_.opening_presented(popup_clock(), sampled);
    if (offline_smoke_ && exercise_controls_) {
        smoke_open_.first = motion_clock();
        if (ready && launch && progress.expand > 0) {
            smoke_open_.initial_extent = progress.expand;
            smoke_open_.moving = smoke_open_.first;
        }
    }
    if (!ready) finish_popup(opening);
}

void MainWindow::refresh_transparency() {
    transparency_allowed_ = offline_smoke_ ? exercise_popup_ : transparency_requested();
    backdrop_initialized_ = false;
}

}  // namespace szu::app
