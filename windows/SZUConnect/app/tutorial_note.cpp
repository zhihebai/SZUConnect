#include "tutorial_note.hpp"
#include "info_popover_placement.hpp"
#include "window_frame.hpp"
#include <windowsx.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace szu::app {
namespace {
constexpr UINT kInvoke = WM_APP + 77;
constexpr UINT kFrame = WM_APP + 78;
constexpr std::array<const char*, 4> commands{"tutorial.next", "tutorial.back", "tutorial.focus", "tutorial.close"};
PopoverRect bounds(RECT r) { return {float(r.left), float(r.top), float(r.right), float(r.bottom)}; }
}

TutorialNote::~TutorialNote() {
    motion_.stop();
    if (access_) access_->disconnect();
    if (hwnd_) DestroyWindow(hwnd_);
}

bool TutorialNote::create() {
    WNDCLASSEXW wc{sizeof wc};
    wc.lpfnWndProc = window_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"SZUConnect.GuideNote";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, T("guide.welcome.title").c_str(),
        WS_POPUP, 0, 0, 1, 1, ctx_.hwnd, nullptr, wc.hInstance, this);
    if (!window) return false;
    if (!canvas_.init() || !canvas_.attach(window, dpi_)) {
        DestroyWindow(window);
        return false;
    }
    const BOOL off = TRUE;
    DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof off);
    access_ = std::make_unique<Accessibility>(*this);
    return true;
}

void TutorialNote::update_material(bool glass) {
    glass_ = glass && !palette_.high_contrast;
    if (untinted_) set_panel_blur(hwnd_, false);
    const int none = 1, acrylic = 3;
    const MARGINS full{-1, -1, -1, -1}, plain{1, 1, 1, 1};
    untinted_ = glass_ && SUCCEEDED(DwmSetWindowAttribute(hwnd_, 38, &none, sizeof none)) && set_panel_blur(hwnd_, true);
    if (glass_ && (untinted_ || SUCCEEDED(DwmSetWindowAttribute(hwnd_, 38, &acrylic, sizeof acrylic))) &&
        SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &full)) && canvas_.use_backdrop(true)) return;
    if (untinted_) set_panel_blur(hwnd_, false);
    untinted_ = false;
    DwmSetWindowAttribute(hwnd_, 38, &none, sizeof none);
    DwmExtendFrameIntoClientArea(hwnd_, &plain);
    canvas_.use_backdrop(false);
}

bool TutorialNote::show(RECT anchor, const Palette& palette, float dpi, float text_scale, bool move_only, bool glass) {
    MONITORINFO monitor{sizeof monitor};
    RECT parent{};
    const bool welcome = guide_name(ctx_.ui.tutorial_step) == "welcome";
    if (!welcome && !GetWindowRect(ctx_.hwnd, &parent)) return false;
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
    const bool changed = !hwnd_ || !IsWindowVisible(hwnd_) || step_ != ctx_.ui.tutorial_step;
    const bool appearance = !hwnd_ || dpi != dpi_ || text_scale != text_scale_ ||
        palette_.dark != palette.dark || palette_.high_contrast != palette.high_contrast;
    dpi_ = dpi;
    if (!hwnd_ && !create()) return false;
    const bool material = appearance || glass_ != (glass && !palette.high_contrast);
    if (appearance) {
        palette_ = palette;
        text_scale_ = text_scale;
        canvas_.set_dpi(dpi);
        canvas_.set_text_scale(text_scale);
        apply_flyout_frame(hwnd_, palette_);
    }
    if (material) update_material(glass);
    if (changed || appearance || !move_only)
        motion_.policy(palette_.high_contrast || ctx_.ui.home_reduced_motion);
    if (changed) {
        turn_ = step_ && IsWindowVisible(hwnd_) ? (step_ < ctx_.ui.tutorial_step ? 1 : -1) : 0;
        step_ = ctx_.ui.tutorial_step;
        ++serial_;
        access_->invalidate_nodes();
        interaction_ = {};
        if (GetCapture() == hwnd_) ReleaseCapture();
        scene_.layers.front().scroll = 0;
    }
    const float scale = host_scale();
    auto work = bounds(monitor.rcWork);
    const float margin = 8 * scale;
    work.left += margin; work.top += margin; work.right -= margin; work.bottom -= margin;
    const float max_width = std::min(280.f + 112.f * (text_scale - 1.f), (work.right - work.left) / scale);
    const auto arrange = [&](float w) {
        if (!move_only || changed || appearance || width_ != w) {
            width_ = w;
            build_tutorial_note(scene_, canvas_, ctx_, w, 0);
        }
        const float h = scene_.layers.front().content_height;
        return place_guide_note(work, bounds(anchor), bounds(parent), std::ceil(w * scale), std::ceil(h * scale),
                                scale, welcome);
    };
    auto placement = arrange(max_width);
    const float available = (std::floor(placement.right) - std::ceil(placement.left)) / scale;
    if (available >= 180 && available < max_width) placement = arrange(available);
    RECT next{LONG(std::ceil(placement.left)), LONG(std::ceil(placement.top)),
              LONG(std::floor(placement.right)), LONG(std::floor(placement.bottom))};
    if (next.right - next.left < 180 * scale || next.bottom - next.top < 54 * scale) return false;
    auto& page = scene_.layers.front();
    page.viewport.bottom = (next.bottom - next.top) / scale;
    scene_.clamp_scroll(0);
    const bool moved = !EqualRect(&frame_, &next);
    const bool pointed = !EqualRect(&anchor_, &anchor);
    if (moved || appearance) {
        interaction_.hovered.clear();
        interaction_.pressed.clear();
        if (GetCapture() == hwnd_) ReleaseCapture();
    }
    anchor_ = anchor;
    frame_ = next;
    if ((changed || moved) && !SetWindowPos(hwnd_, nullptr, next.left, next.top,
        next.right - next.left, next.bottom - next.top, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER)) return false;
    if (changed) motion_.enter(hwnd_, kFrame);
    if (changed || material || moved || pointed || !move_only) InvalidateRect(hwnd_, nullptr, FALSE);
    if (changed) {
        if (!IsWindowVisible(hwnd_)) show_painted(hwnd_, SW_SHOWNOACTIVATE);
        else UpdateWindow(hwnd_);
        motion_.presented();
        access_->structure_changed();
        access_->live_region("tutorial.coach.title");
    }
    if (changed || material || moved || pointed) update_leader();
    return true;
}

void TutorialNote::hide() {
    motion_.stop();
    tracking_ = false;
    if (leader_) ShowWindow(leader_, SW_HIDE);
    if (!hwnd_ || !step_) return;
    ++serial_;
    step_ = 0;
    if (access_) access_->invalidate_nodes();
    if (GetCapture() == hwnd_) ReleaseCapture();
    interaction_ = {};
    ShowWindow(hwnd_, SW_HIDE);
}

bool TutorialNote::host_interactive() const {
    return step_ && step_ == ctx_.ui.tutorial_step && ctx_.ui.tutorial_visible && ctx_.ui.overlays.empty() &&
        hwnd_ && IsWindowVisible(hwnd_) && IsWindowEnabled(hwnd_) && IsWindowEnabled(ctx_.hwnd) &&
        (guide_name(step_) == "welcome" ? !IsWindowVisible(ctx_.hwnd) :
         IsWindowVisible(ctx_.hwnd) && !IsIconic(ctx_.hwnd));
}

std::string TutorialNote::host_focus() const {
    return host_interactive() && GetFocus() == hwnd_ ? interaction_.focused : std::string{};
}

void TutorialNote::focus_next() { host_set_focus("tutorial.next"); }

void TutorialNote::host_set_focus(const std::string& id) {
    auto* w = scene_.find(id);
    if (!host_interactive() || !w || !w->focusable || !w->enabled) return;
    interaction_.focused = id;
    const auto r = scene_.visible_rect(*w);
    const auto& v = scene_.layers.front().viewport;
    const auto pad = std::clamp(((v.bottom - v.top) - (r.bottom - r.top)) / 2, 0.f, 4.f);
    if (r.top < v.top + pad) scroll(r.top - v.top - pad);
    else if (r.bottom > v.bottom - pad) scroll(r.bottom - v.bottom + pad);
    SetFocus(hwnd_);
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (GetFocus() == hwnd_) access_->focus_changed(interaction_.focused);
}

void TutorialNote::host_activate(const std::string& id) {
    if (!host_interactive()) return;
    for (size_t i = 0; i != commands.size(); ++i)
        if (id == commands[i]) PostMessageW(hwnd_, kInvoke, serial_, LPARAM(i));
}

void TutorialNote::dispatch(std::string id) {
    if (!host_interactive()) return;
    const auto* w = scene_.find(id);
    if (!w || !w->enabled || !w->action) return;
    const auto action = w->action;
    const bool keyboard = !interaction_.focused.empty();
    if (GetActiveWindow() == hwnd_ && IsWindowVisible(ctx_.hwnd)) SetActiveWindow(ctx_.hwnd);
    action();
    if (keyboard && host_interactive() && id != "tutorial.focus" && GetFocus() == ctx_.hwnd) focus_next();
}

void TutorialNote::scroll(float delta) {
    auto& page = scene_.layers.front();
    const auto previous = page.scroll;
    page.scroll += delta;
    scene_.clamp_scroll(0);
    if (page.scroll == previous) return;
    interaction_.hovered.clear();
    if (GetCapture() == hwnd_) ReleaseCapture();
    InvalidateRect(hwnd_, nullptr, FALSE);
}

void TutorialNote::paint_note() {
    motion_.sample(hwnd_, kFrame, scene_, interaction_);
    const auto fade = motion_.opacity();
    // Keep the leader, border and navigation stationary when changing steps.
    // Only the new lines of text (and matching symbols) move, never hit targets.
    const auto dy = turn_ * 3.f * (1.f - static_cast<float>(eased(Ease::out, motion_.progress())));
    for (auto& w : scene_.widgets) {
        if (w.kind != Kind::text && w.kind != Kind::icon) continue;
        w.look.dy = dy;
        w.look.alpha = turn_ ? .25f + .75f * fade : 1.f;
    }
    const float alpha = turn_ ? 1.f : (canvas_.has_backdrop() ? fade : .25f + .75f * fade);
    if (!canvas_.begin(alpha)) return;
    const float width = (frame_.right - frame_.left) / host_scale();
    const float height = scene_.layers.front().viewport.bottom;
    auto tint = scene_.backdrop(palette_, canvas_.has_backdrop());
    if (canvas_.has_backdrop()) tint.a *= alpha;
    paint(canvas_, palette_, scene_, interaction_, width, height, 0, tint);
    canvas_.flyout_rim(palette_, width, height);
    if (alpha < 1 && !canvas_.has_backdrop()) canvas_.reveal(tint, alpha);
    if (!canvas_.end()) InvalidateRect(hwnd_, nullptr, FALSE);
}

void TutorialNote::update_leader() {
    if (!leader_) {
        const DWORD style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED;
        leader_ = CreateWindowExW(style, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, hwnd_,
                                  nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!leader_) return;
    }
    const auto scale = host_scale();
    const auto line = guide_leader(bounds(anchor_), bounds(frame_), scale);
    const float dx = line.end_x - line.start_x, dy = line.end_y - line.start_y;
    const float length2 = dx * dx + dy * dy;
    const int pad = int(std::ceil(scale * 3)) + 1;
    POINT at{LONG(std::floor(std::min(line.start_x, line.end_x))) - pad,
             LONG(std::floor(std::min(line.start_y, line.end_y))) - pad};
    SIZE size{LONG(std::ceil(std::abs(dx))) + pad * 2, LONG(std::ceil(std::abs(dy))) + pad * 2};
    if (length2 < 1 || size.cx > 8192 || size.cy > 8192 || size.cx * size.cy > 2 * 1024 * 1024) {
        ShowWindow(leader_, SW_HIDE);
        return;
    }
    const auto color = palette_.high_contrast ? palette_.text_primary : palette_.accent;
    const auto radius = scale * (palette_.high_contrast ? 1.f : .5f);
    const auto alpha = palette_.high_contrast ? 255.f : 184.f;
    BITMAPINFO bitmap{};
    auto& header = bitmap.bmiHeader;
    header.biSize = sizeof header;
    header.biWidth = size.cx;
    header.biHeight = -size.cy;
    header.biPlanes = 1;
    header.biBitCount = 32;
    void* bits = nullptr;
    auto dib = CreateDIBSection(nullptr, &bitmap, DIB_RGB_COLORS, &bits, nullptr, 0);
    auto dc = CreateCompatibleDC(nullptr);
    bool ready = false;
    if (dib && bits && dc) {
        auto* pixels = static_cast<DWORD*>(bits);
        for (LONG row = 0; row < size.cy; ++row) {
            for (LONG col = 0; col < size.cx; ++col) {
                const float x = at.x + col + .5f - line.start_x, y = at.y + row + .5f - line.start_y;
                const float t = std::clamp((x * dx + y * dy) / length2, 0.f, 1.f);
                const float a = x - t * dx, b = y - t * dy;
                const float stroke = radius - std::sqrt(a * a + b * b);
                const float end = 1.8f * scale - std::sqrt((x - dx) * (x - dx) + (y - dy) * (y - dy));
                const DWORD opacity = DWORD(alpha * std::clamp(.5f + std::max(stroke, end), 0.f, 1.f) + .5f);
                *pixels++ = (opacity << 24) | (DWORD(opacity * color.r) << 16) |
                            (DWORD(opacity * color.g) << 8) | DWORD(opacity * color.b);
            }
        }
        const auto old = SelectObject(dc, dib);
        if (old && old != HGDI_ERROR) {
            POINT source{};
            BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            ready = UpdateLayeredWindow(leader_, nullptr, &at, &size, dc, &source, 0, &blend, ULW_ALPHA) != FALSE;
            SelectObject(dc, old);
        }
    }
    if (dc) DeleteDC(dc);
    if (dib) DeleteObject(dib);
    ShowWindow(leader_, ready ? SW_SHOWNOACTIVATE : SW_HIDE);
}
LRESULT CALLBACK TutorialNote::window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<TutorialNote*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        self = static_cast<TutorialNote*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TutorialNote::handle(UINT msg, WPARAM wp, LPARAM lp) {
    const auto hit = [&]() -> std::string {
        if (host_interactive())
            if (const auto* w = scene_.hit(GET_X_LPARAM(lp) / host_scale(), GET_Y_LPARAM(lp) / host_scale())) return w->id;
        return {};
    };
    switch (msg) {
    case kFrame:
        if (motion_.frame(wp, host_interactive(), canvas_)) {
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);
        }
        return 0;
    case WM_SETTINGCHANGE:
        motion_.policy(palette_.high_contrast || ctx_.ui.home_reduced_motion);
        if (step_) InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_SHOWWINDOW:
        if (!wp) motion_.stop();
        break;
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: canvas_.resize(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        if (step_) paint_note();
        EndPaint(hwnd_, &ps);
        return 0;
    }
    case WM_MOUSEACTIVATE: return guide_name(step_) == "welcome" ? MA_ACTIVATE : MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        if (!tracking_) {
            TRACKMOUSEEVENT leave{sizeof leave, TME_LEAVE, hwnd_, 0};
            tracking_ = TrackMouseEvent(&leave) != FALSE;
        }
        const auto hover = hit();
        if (hover != interaction_.hovered) {
            interaction_.hovered = hover;
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        tracking_ = false;
        if (!interaction_.hovered.empty()) {
            interaction_.hovered.clear();
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN:
        interaction_.hovered = interaction_.pressed = hit();
        if (!interaction_.pressed.empty()) SetCapture(hwnd_);
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_LBUTTONUP: {
        const auto id = hit();
        const bool invoke = GetCapture() == hwnd_ && !id.empty() && id == interaction_.pressed;
        interaction_.pressed.clear();
        if (GetCapture() == hwnd_) ReleaseCapture();
        else InvalidateRect(hwnd_, nullptr, FALSE);
        if (invoke) dispatch(id);
        return 0;
    }
    case WM_CANCELMODE:
        if (GetCapture() == hwnd_) ReleaseCapture();
        [[fallthrough]];
    case WM_CAPTURECHANGED:
        interaction_.pressed.clear();
        interaction_.hovered.clear();
        InvalidateRect(hwnd_, nullptr, FALSE);
        return 0;
    case WM_MOUSEWHEEL: scroll(-GET_WHEEL_DELTA_WPARAM(wp) * .4f); return 0;
    case WM_KILLFOCUS:
        interaction_.focused.clear();
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_KEYDOWN:
        if (!host_interactive()) return 0;
        if (wp == VK_TAB || wp == VK_F6) {
            const auto order = scene_.focus_order();
            auto cur = std::find_if(order.begin(), order.end(), [&](const Widget* w) { return w->id == interaction_.focused; });
            const auto next = int(cur - order.begin()) + (GetKeyState(VK_SHIFT) < 0 ? -1 : 1);
            if (guide_name(step_) == "welcome") {
                if (!order.empty()) {
                    const int count = static_cast<int>(order.size());
                    const int index = cur == order.end() ? (GetKeyState(VK_SHIFT) < 0 ? count - 1 : 0) : (next + count) % count;
                    host_set_focus(order[index]->id);
                }
            } else if (wp == VK_F6 || next < 0 || next >= int(order.size())) SetFocus(ctx_.hwnd);
            else host_set_focus(order[next]->id);
            return 0;
        }
        if (wp == VK_UP || wp == VK_DOWN) scroll(wp == VK_UP ? -32.f : 32.f);
        if (wp == VK_NEXT || wp == VK_PRIOR) scroll((wp == VK_NEXT ? .8f : -.8f) * scene_.layers.front().viewport.bottom);
        if (wp == VK_HOME || wp == VK_END)
            scroll((wp == VK_HOME ? -1.f : 1.f) * scene_.layers.front().content_height);
        if (!(lp & (1L << 30))) {
            if (wp == VK_ESCAPE) dispatch("tutorial.close");
            if ((wp == VK_RETURN || wp == VK_SPACE) && !interaction_.focused.empty()) {
                if (const auto* button = scene_.find(interaction_.focused)) {
                    const auto r = scene_.visible_rect(*button);
                    const auto& v = scene_.layers.front().viewport;
                    // First press reveals the focused action, even at maximum text scale.
                    const auto shown = std::min(r.bottom, v.bottom) - std::max(r.top, v.top);
                    if (shown + .01f < std::min(r.bottom - r.top, v.bottom - v.top)) host_set_focus(button->id);
                    else dispatch(button->id);
                }
            }
        }
        return 0;
    case WM_GETOBJECT: if (access_) return access_->on_get_object(wp, lp); break;
    case kInvoke:
        if (wp == serial_ && size_t(lp) < commands.size()) dispatch(commands[size_t(lp)]);
        return 0;
    case WM_CLOSE: dispatch("tutorial.close"); return 0;
    case WM_DESTROY:
        motion_.stop();
        if (leader_ && IsWindow(leader_)) DestroyWindow(leader_);
        leader_ = nullptr;
        if (access_) access_->disconnect();
        return 0;
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0); hwnd_ = nullptr; return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}
} // namespace szu::app
