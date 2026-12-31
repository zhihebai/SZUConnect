#include "compact_window.hpp"
#include "compact_motion.hpp"
#include "szu_design.hpp"
#include "widget_motion.hpp"
#include <dwmapi.h>

namespace szu::app {
namespace {

LONG span_x(RECT r) { return r.right - r.left; }
LONG span_y(RECT r) { return r.bottom - r.top; }
LONG round_px(double value) { return std::lround(value); }
LONG pixels(LONG dip, UINT dpi) { return static_cast<LONG>(std::ceil(dip * (dpi / 96.))); }
LONG gap(UINT dpi) { return MulDiv(CompactWindow::inset, static_cast<int>(dpi), 96); }

MONITORINFO monitor_info(HMONITOR display) {
    MONITORINFO screen{};
    screen.cbSize = sizeof screen;
    if (!GetMonitorInfoW(display, &screen)) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &screen.rcWork, 0);
        screen.rcMonitor = screen.rcWork;
    }
    return screen;
}

RECT work_area(HMONITOR display) { return monitor_info(display).rcWork; }

RECT frame_of(HWND window) {
    RECT frame{};
    GetWindowRect(window, &frame);
    return frame;
}

int client_height(HWND window) {
    RECT area{};
    GetClientRect(window, &area);
    return MulDiv(span_y(area), 96, static_cast<int>(GetDpiForWindow(window)));
}

motion::Bounds to_bounds(RECT r) {
    return {static_cast<double>(r.left), static_cast<double>(r.top),
            static_cast<double>(span_x(r)), static_cast<double>(span_y(r))};
}

RECT to_frame(motion::Bounds bounds) {
    return {round_px(bounds.left), round_px(bounds.top),
            round_px(bounds.left + bounds.width), round_px(bounds.top + bounds.height)};
}

motion::TrayLayout placement(POINT anchor, SIZE icon, SIZE size, UINT dpi) {
    const auto display = monitor_info(MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST));
    const auto work = to_bounds(display.rcWork);
    const motion::Point center{double(anchor.x), double(anchor.y)};
    const auto edge = motion::tray_edge(center, work, to_bounds(display.rcMonitor));
    return motion::tray_layout(center, work, size.cx, size.cy, icon.cx, icon.cy, dpi, edge);
}

}  // namespace

RECT CompactWindow::fit(RECT frame, RECT work, LONG margin) noexcept {
    const LONG w = std::max(1L, span_x(work));
    const LONG h = std::max(1L, span_y(work));
    const LONG mx = std::clamp(margin, 0L, (w - 1) / 2);
    const LONG my = std::clamp(margin, 0L, (h - 1) / 2);
    const LONG cx = std::clamp(span_x(frame), 1L, w - 2 * mx);
    const LONG cy = std::clamp(span_y(frame), 1L, h - 2 * my);
    const LONG x = std::clamp(frame.left, work.left + mx, work.left + w - mx - cx);
    const LONG y = std::clamp(frame.top, work.top + my, work.top + h - my - cy);
    return {x, y, x + cx, y + cy};
}

RECT CompactWindow::place(POINT anchor, SIZE size, RECT work, LONG margin, UINT dpi) noexcept {
    const motion::Point center{double(anchor.x), double(anchor.y)};
    const auto bounds = to_bounds(work);
    const auto edge = motion::tray_edge(center, bounds);
    return to_frame(motion::tray_layout(center, bounds, size.cx, size.cy, 0, 0, dpi, edge,
                                        dpi ? margin * 96.0 / dpi : margin).panel);
}

POINT CompactWindow::dragged_origin(const motion::PanelPull& pull, POINT pointer, UINT dpi) noexcept {
    const double scale = dpi / 96.;
    return {pointer.x - round_px((pull.origin.x - pull.initial.left) * scale),
            pointer.y - round_px((pull.origin.y - pull.initial.top) * scale)};
}

RECT CompactWindow::dragged_frame(const motion::PanelPull& pull, POINT pointer, UINT dpi, SIZE client_dip,
                                  RECT borders, RECT work) noexcept {
    const auto origin = dragged_origin(pull, pointer, dpi);
    // Keep the measured content height separate from the work-area cap.
    const LONG cy = client_dip.cy ? pixels(client_dip.cy, dpi) : round_px(pull.initial.height * dpi / 96.);
    return fit({origin.x + borders.left, origin.y, origin.x + pixels(client_dip.cx, dpi) + borders.right,
                origin.y + cy + borders.bottom}, work, gap(dpi));
}

LRESULT CompactWindow::calculate_client(HWND window, WPARAM extended, LPARAM data) {
    return IsZoomed(window) ? DefWindowProcW(window, WM_NCCALCSIZE, extended, data) : 0;
}

SIZE CompactWindow::outer_size(HWND, UINT dpi, int client_width, int height_dip) {
    return {pixels(client_width, dpi), pixels(height_dip, dpi)};
}

bool CompactWindow::same_app(HWND target) {
    DWORD pid = 0;
    if (target) GetWindowThreadProcessId(target, &pid);
    return pid == GetCurrentProcessId();
}

bool CompactWindow::has_visible_owner_popup(HWND window) {
    const HWND popup = GetLastActivePopup(window);
    return popup && popup != window && IsWindowVisible(popup);
}

void CompactWindow::anchor(POINT point, SIZE icon_size) {
    anchor_ = point;
    icon_size_ = icon_size;
    reanchoring_ = false;
    fresh_ = true;
}

void CompactWindow::reanchor(POINT point, SIZE icon_size) {
    if (!anchor_) return;
    if (point.x == anchor_->x && point.y == anchor_->y && icon_size.cx == icon_size_.cx && icon_size.cy == icon_size_.cy)
        return;
    anchor_ = point;
    icon_size_ = icon_size;
    reanchoring_ = !fresh_;
}

std::optional<motion::TrayLayout> CompactWindow::tray_layout(HWND window) const {
    if (!anchor_ || !window || previous_ || IsZoomed(window) || IsIconic(window)) return std::nullopt;
    const RECT frame = frame_of(window);
    if (IsRectEmpty(&frame)) return std::nullopt;
    const UINT dpi = GetDpiForWindow(window);
    const auto layout = placement(*anchor_, icon_size_, {span_x(frame), span_y(frame)}, dpi);
    // Closing during a resize must use the currently displayed frame.
    return motion::tray_at_panel(layout.origin, layout.edge, to_bounds(frame), dpi, layout.has_symbol, layout.work);
}

bool CompactWindow::start_track(HWND window, Track track) {
    if (!window || !clock_.start(window, frame_message)) return false;
    tracks_ |= static_cast<unsigned>(track);
    return true;
}

void CompactWindow::stop_track(Track track) {
    tracks_ &= ~static_cast<unsigned>(track);
    if (!tracks_) clock_.stop();
}

void CompactWindow::set_text_scale(float scale) {
    const int next = static_cast<int>(std::ceil(width * std::clamp(scale, 1.f, 2.25f)));
    if (next == panel_width_) return;
    panel_width_ = next;
    if (anchor_) reanchoring_ = true;
}

void CompactWindow::reset(HWND window) {
    stop_animation(window);
    KillTimer(window, dismissal_timer);
    if (dragging()) end_pull(window, true);
    sizing_ = false;
    anchor_.reset();
    reanchoring_ = false;
    previous_.reset();
    fitted_page_.reset();
    list_height_override_.reset();
    fresh_ = true;
    // Retire the detached resize border while hidden. Recompute the
    // anchor, DPI and content size on the next presentation as usual.
    if (!placing_ && !IsWindowVisible(window) && !IsIconic(window) && !IsZoomed(window) &&
        (GetWindowLongPtrW(window, GWL_STYLE) & WS_THICKFRAME)) {
        const RECT frame = frame_of(window);
        if (set_attached_style(window, true)) position(window, frame, true);
    }
}

void CompactWindow::position(HWND window, RECT frame, bool style_changed, bool first_resize) {
    const RECT current = frame_of(window);
    if (!style_changed && EqualRect(&current, &frame)) return;
    const bool was_placing = placing_;
    placing_ = true;
    UINT flags = SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    if (style_changed) flags |= SWP_FRAMECHANGED;
    if (dragging() && (style_changed || first_resize)) {
        flags |= SWP_NOREDRAW;
        // WM_SIZE publishes the new client. Adding WS_THICKFRAME at the
        // same bounds must preserve those pixels until the next paint.
        if (EqualRect(&current, &frame)) flags |= SWP_NOSIZE | SWP_NOMOVE;
        else flags |= SWP_NOCOPYBITS;
    }
    SetWindowPos(window, nullptr, frame.left, frame.top, span_x(frame), span_y(frame), flags);
    placing_ = was_placing;
}

bool CompactWindow::set_attached_style(HWND window, bool attached) {
    // Suppress the opaque non-client pass before the resize frame is enabled.
    // The client handles edge hits, while Windows still owns resizing and snapping.
    const auto policy = attached ? DWMNCRP_USEWINDOWSTYLE : DWMNCRP_DISABLED;
    if (!attached) DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof policy);
    const auto style = GetWindowLongPtrW(window, GWL_STYLE);
    const auto next = attached ? style & ~static_cast<LONG_PTR>(WS_THICKFRAME) : style | WS_THICKFRAME;
    if (style != next) SetWindowLongPtrW(window, GWL_STYLE, next);
    const auto original_ex = GetWindowLongPtrW(window, GWL_EXSTYLE);
    auto ex = original_ex & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW | WS_EX_APPWINDOW);
    ex |= attached ? WS_EX_TOOLWINDOW : WS_EX_APPWINDOW;
    if (ex != original_ex) SetWindowLongPtrW(window, GWL_EXSTYLE, ex);
    if (attached) DwmSetWindowAttribute(window, DWMWA_NCRENDERING_POLICY, &policy, sizeof policy);
    const BOOL custom_transition = attached;
    DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &custom_transition, sizeof custom_transition);
    return style != next || ex != original_ex;
}

void CompactWindow::prepare(HWND window, bool attached, bool utility) {
    if (placing_ || dragging() || sizing_ || IsIconic(window)) return;
    if (fresh_ || (reanchoring_ && attached && !previous_)) {
        const bool initial = fresh_;
        const UINT original_dpi = GetDpiForWindow(window);
        const RECT original = frame_of(window);
        const int target_height = initial ? height : client_height(window);
        if (!initial) stop_animation(window);
        fresh_ = false;
        reanchoring_ = false;
        bool frame_changed = initial && set_attached_style(window, attached);
        if (IsZoomed(window)) {
            frame_changed = true;
            const LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
            SetWindowLongPtrW(window, GWL_STYLE, style & ~static_cast<LONG_PTR>(WS_MAXIMIZE));
        }
        for (int pass = 0; pass != 2; ++pass) {
            const UINT dpi = GetDpiForWindow(window);
            SIZE size = outer_size(window, dpi, panel_width_, target_height);
            if (!initial && dpi == original_dpi) size.cy = span_y(original);
            if (attached && anchor_) {
                position(window, to_frame(placement(*anchor_, icon_size_, size, dpi).panel), frame_changed);
            } else {
                const auto work = work_area(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
                const LONG x = work.left + (span_x(work) - size.cx) / 2;
                const LONG y = work.top + (span_y(work) - size.cy) / 2;
                position(window, fit({x, y, x + size.cx, y + size.cy}, work, gap(dpi)), frame_changed);
            }
            if (dpi == GetDpiForWindow(window)) break;
        }
    }
    if (IsZoomed(window) || utility == previous_.has_value()) return;
    stop_animation(window);
    const UINT dpi = GetDpiForWindow(window);
    const auto monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const RECT work = work_area(monitor);
    if (utility) {
        const RECT frame = frame_of(window);
        previous_ = SavedFrame{frame, monitor, dpi};
        const SIZE size = outer_size(window, dpi, utility_width, utility_height);
        const LONG x = frame.left + (span_x(frame) - size.cx) / 2;
        const LONG y = frame.top + (span_y(frame) - size.cy) / 2;
        position(window, fit({x, y, x + size.cx, y + size.cy}, work, gap(dpi)));
    } else {
        RECT frame = previous_->frame;
        if ((previous_->monitor != monitor || previous_->dpi != dpi) && previous_->dpi) {
            const RECT current = frame_of(window);
            const LONG cx = MulDiv(span_x(frame), dpi, previous_->dpi);
            const LONG cy = MulDiv(span_y(frame), dpi, previous_->dpi);
            const LONG x = current.left + (span_x(current) - cx) / 2;
            const LONG y = current.top + (span_y(current) - cy) / 2;
            frame = {x, y, x + cx, y + cy};
        }
        previous_.reset();
        if (attached && anchor_) {
            position(window, to_frame(placement(*anchor_, icon_size_, {span_x(frame), span_y(frame)}, dpi).panel));
        } else position(window, fit(frame, work, gap(dpi)));
    }
}

float CompactWindow::fit_page(HWND window, PageLayout page, int measured, bool typing, bool animate) {
    if (placing_ || dragging() || sizing_ || IsZoomed(window) || IsIconic(window)) return static_cast<float>(client_height(window));
    const auto dpi = GetDpiForWindow(window);
    const auto frame = frame_of(window);
    const auto work = work_area(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
    // Keep a transient status line's space until the page changes. A keystroke
    // may change validation or the available actions, but never moves the editor.
    if (IsWindowVisible(window) && fitted_page_ == page &&
        (typing || (measured < page_height_ && page_height_ - measured <= 32)))
        measured = page_height_;
    const bool turn = fitted_page_ && fitted_page_->tab != page.tab;
    const bool smooth = animate && fitted_page_ && !page.guide_step && !fitted_page_->guide_step &&
        page.text_scale == fitted_page_->text_scale && !revealing_tool() &&
        (turn || resizing() || (!typing && std::abs(measured - page_height_) > 32));
    fitted_page_ = page;
    page_height_ = measured;
    const LONG outer_height = outer_size(window, dpi, utility_width, measured).cy;
    const auto next = fit({frame.left, frame.top, frame.right, frame.top + outer_height}, work, gap(dpi));
    if (revealing_tool()) position(window, next);
    else resize_to(window, frame, next, false, smooth, motion::WindowMotion::pane_duration);
    return span_y(next) * 96.f / dpi;
}

void CompactWindow::fit_content(HWND window, bool attached, bool expanded, int measured, bool animate_resize) {
    fitted_page_.reset();
    if (placing_ || (dragging() && attached) || sizing_ || previous_ || IsZoomed(window) || IsIconic(window)) return;
    // Detaching adds the measured title strip while the pointer is still down.
    // Fit it now, without a resize animation competing with pointer movement.
    if (dragging()) animate_resize = false;
    const UINT dpi = GetDpiForWindow(window);
    const RECT frame = frame_of(window);
    const int height_dip = expanded && list_height_override_ ? *list_height_override_ : std::max(min_height, measured);
    if (dragging()) pull_height_ = height_dip;
    const SIZE size = outer_size(window, dpi, panel_width_, height_dip);
    RECT next{};
    if (attached && anchor_) {
        next = to_frame(placement(*anchor_, icon_size_, size, dpi).panel);
        if (reanchoring_) animate_resize = false;
        reanchoring_ = false;
    } else {
        const auto work = work_area(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
        next = fit({frame.left, frame.top, frame.right, frame.top + size.cy}, work, gap(dpi));
    }
    resize_to(window, frame, next, attached, animate_resize, motion::WindowMotion::panel_duration);
}

void CompactWindow::resize_to(HWND window, RECT frame, RECT next, bool attached, bool animate_resize, double duration) {
    if (!resizing() && EqualRect(&frame, &next)) {
        if (!animate_resize) finish_reveal(window);
        return;
    }
    if (!animate_resize || !IsWindowVisible(window) || span_x(frame) != span_x(next)) {
        stop_animation(window);
        position(window, next);
        return;
    }
    if (!animating_) {
        motion_.show(to_bounds(frame), attached, true);
        motion_.set_reduced(false);
        frame_time_ = motion_clock();
        animating_ = start_track(window, Track::window);
    }
    if (animating_) motion_.resize(to_bounds(next), duration);
    else position(window, next);
}

void CompactWindow::toggle_width(HWND window, bool expand) {
    if (IsZoomed(window) || previous_ || dragging()) return;
    stop_animation(window);
    const UINT dpi = GetDpiForWindow(window);
    const RECT frame = frame_of(window);
    const RECT work = work_area(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
    const LONG cx = outer_size(window, dpi, expand ? expanded_width : panel_width_, height).cx;
    list_height_override_.reset();
    position(window, fit({frame.left, frame.top, frame.left + cx, frame.bottom}, work, gap(dpi)));
}

void CompactWindow::resize_started(HWND window) {
    stop_animation(window);
    sizing_ = true;
    initial_height_ = client_height(window);
}

void CompactWindow::resize_ended(HWND window, bool expanded) {
    if (!sizing_) return;
    sizing_ = false;
    const int current = client_height(window);
    if (expanded && !previous_ && !IsZoomed(window) && initial_height_ != current)
        list_height_override_ = std::max(244, current);
}

void CompactWindow::begin_pull(HWND window, POINT point, int detached_height) {
    if (dragging() || sizing_ || IsZoomed(window)) return;
    stop_animation(window);
    const RECT frame = frame_of(window);
    pull_height_ = std::max(min_height, detached_height);
    pull_work_ = {};
    pull_scale_ = GetDpiForWindow(window) / 96.;
    pull_ = motion::PanelPull{{point.x / pull_scale_, point.y / pull_scale_},
                             {frame.left / pull_scale_, frame.top / pull_scale_,
                              span_x(frame) / pull_scale_, span_y(frame) / pull_scale_}};
    SetCapture(window);
    if (GetCapture() != window) pull_.reset();
}

std::optional<CompactWindow::Detach> CompactWindow::detach_client(HWND window, POINT point) const {
    if (!pull_ || !pull_->update({point.x / pull_scale_, point.y / pull_scale_}, false, 0).detached)
        return std::nullopt;
    const auto display = MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST);
    if (display != MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST)) return std::nullopt;
    const auto dpi = GetDpiForWindow(window);
    const auto frame = dragged_frame(*pull_, point, dpi, {panel_width_, pull_height_}, {}, work_area(display));
    const SIZE client{span_x(frame), span_y(frame)};
    if (client.cx <= 0 || client.cy <= 0) return std::nullopt;
    return Detach{frame, client};
}

bool CompactWindow::move_pull(HWND window, POINT point, bool detached, bool& refit, const Detach* first) {
    refit = false;
    if (!pull_) return detached;
    const auto step = pull_->update({point.x / pull_scale_, point.y / pull_scale_}, detached, 0);
    const bool changed = !detached && step.detached;
    if (changed) {
        anchor_.reset();
        reanchoring_ = false;
        // Present the detached layout before enabling the native resize style.
        if (!first) set_attached_style(window, false);
    }
    if (!pull_) return step.detached;
    const auto pull = *pull_;
    const auto display = step.detached ? MonitorFromPoint(point, MONITOR_DEFAULTTONEAREST)
                                       : MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    const auto work = work_area(display);
    refit = step.detached && (changed || !EqualRect(&pull_work_, &work));
    pull_work_ = work;
    for (int pass = 0; pass != 2; ++pass) {
        const auto dpi = GetDpiForWindow(window);
        RECT bounds{};
        const auto* stage = changed && !pass ? first : nullptr;
        if (stage) {
            bounds = stage->frame;
        } else if (refit) {
            // Start from client DIPs on each display. A suggested DPI frame
            // already includes borders and may have been clipped on the way in.
            bounds = dragged_frame(pull, point, dpi, {panel_width_, pull_height_}, {}, work);
        } else {
            const RECT current = frame_of(window);
            const POINT origin = step.detached ? dragged_origin(pull, point, dpi) :
                                 POINT{round_px(step.frame.left * pull_scale_), round_px(step.frame.top * pull_scale_)};
            bounds = {0, 0, span_x(current), span_y(current)};
            POINT client{};
            if (step.detached && ClientToScreen(window, &client))
                OffsetRect(&bounds, current.left - client.x, current.top - client.y);
            OffsetRect(&bounds, origin.x, origin.y);
            bounds = fit(bounds, work, gap(dpi));
            refit = span_x(bounds) != span_x(current) || span_y(bounds) != span_y(current);
        }
        position(window, bounds, changed && !pass && !stage, stage != nullptr);
        if (stage && IsWindow(window) && IsWindowVisible(window) && !IsIconic(window)) {
            set_attached_style(window, false);
            position(window, stage->frame, true);
        }
        if (!step.detached || !pull_ || GetDpiForWindow(window) == dpi) break;
        refit = true;
    }
    return step.detached;
}

void CompactWindow::end_pull(HWND window, bool detached) {
    if (!pull_) return;
    const auto start = pull_->initial;
    pull_.reset();
    if (GetCapture() == window) ReleaseCapture();
    if (!detached) {
        position(window, to_frame({start.left * pull_scale_, start.top * pull_scale_,
                                   start.width * pull_scale_, start.height * pull_scale_}));
    } else {
        const auto work = work_area(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
        position(window, fit(frame_of(window), work, gap(GetDpiForWindow(window))));
    }
}

bool CompactWindow::begin_reveal(HWND window, bool attached, bool allowed, bool tool) {
    if (!window) return false;
    if (!allowed || limit_motion()) {
        finish_reveal(window);
        return false;
    }
    if (placing_ || dragging() || sizing_ || previous_ ||
        IsWindowVisible(window) || IsIconic(window) || IsZoomed(window)) return false;
    if (animating_) return revealing_tool() || motion_.alpha() < 1;
    const auto frame = frame_of(window);
    if (IsRectEmpty(&frame)) return false;
    if (!start_track(window, Track::window)) return false;
    motion_.show(to_bounds(frame), attached, false);
    if (tool && !attached) {
        // 工具窗只变换画面，实际边框和布局从隐藏首帧开始就位。
        motion_.finish_reveal();
        tool_start_.reset();
        tool_alpha_ = 0;
        tool_time_ = 0;
    }
    frame_time_ = motion_clock();
    animating_ = true;
    return true;
}

float CompactWindow::tool_opacity(double elapsed) noexcept {
    return static_cast<float>(eased(Ease::out, elapsed / design::time::fast));
}

void CompactWindow::tool_presented() {
    // 不把冷启动的字体加载、首次绘制和 ShowWindow 算进入场时间。
    if (revealing_tool() && !tool_start_) tool_start_ = motion_clock();
}

bool CompactWindow::begin_tool_exit(HWND window) {
    if (!window || !IsWindowVisible(window) || IsIconic(window) || IsZoomed(window) ||
        limit_motion() || !start_track(window, Track::window)) return false;
    // 从上次实际呈现的位置折返。关闭期间不再调整外框尺寸。
    if (!revealing_tool()) tool_time_ = design::time::fast;
    motion_.settle();
    tool_exit_ = animating_ = true;
    frame_time_ = motion_clock();
    tool_start_ = frame_time_ + tool_time_;
    return true;
}

void CompactWindow::reverse_tool_exit() {
    if (!tool_exit_) return;
    tool_exit_ = false;
    frame_time_ = motion_clock();
    tool_start_ = frame_time_ - tool_time_;
}

void CompactWindow::finish_reveal(HWND window) {
    if (!revealing_tool() && motion_.alpha() >= 1) return;
    tool_start_.reset();
    tool_exit_ = false;
    tool_alpha_ = 1;
    motion_.finish_reveal();
    if (!resizing()) stop_animation(window);
    if (window && IsWindowVisible(window)) InvalidateRect(window, nullptr, FALSE);
}

void CompactWindow::stop_animation(HWND window) {
    if (animating_) stop_track(Track::window);
    animating_ = false;
    const bool revealing = revealing_tool() || motion_.alpha() < 1;
    tool_start_.reset();
    tool_exit_ = false;
    tool_alpha_ = 1;
    motion_.settle();
    if (revealing && window && IsWindowVisible(window)) InvalidateRect(window, nullptr, FALSE);
}

bool CompactWindow::animate(HWND window) {
    if (!animating_) return false;
    if (!IsWindowVisible(window) || IsIconic(window)) {
        stop_animation(window);
        return false;
    }
    const double now = motion_clock();
    const bool resize = resizing();
    if (tool_start_) {
        tool_time_ = std::clamp(tool_exit_ ? *tool_start_ - now : now - *tool_start_, 0., double(design::time::fast));
        tool_alpha_ = tool_opacity(tool_time_);
    }
    motion_.step(now - frame_time_);
    frame_time_ = now;
    if (resize) position(window, to_frame(motion_.bounds()));
    if (!motion_.live() && !revealing_tool()) stop_animation(window);
    return true;
}

}  // namespace szu::app
