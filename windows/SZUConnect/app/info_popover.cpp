#include "info_popover.hpp"
#include "compact_motion.hpp"
#include "widget_motion.hpp"
#include "window_frame.hpp"
#include "shared_copy.hpp"
#include "shared_tokens.hpp"
#include "szu_design.hpp"
#include "szu/win/text.hpp"
#include <dwmapi.h>
#include <windowsx.h>
#include <algorithm>
#include <cmath>
#include <string_view>

namespace szu::app {
namespace {
constexpr wchar_t kClass[] = L"SZUConnect.InfoPopover.v1";
constexpr UINT kClose = WM_APP + 71;
constexpr UINT kFrame = WM_APP + 72;
constexpr float kPad = 16, kTop = 8, kTarget = tokens::kSizeMinTarget, kIndent = 48;
constexpr float kParagraphGap = 10;
PopoverRect rect(const RECT& r) { return {float(r.left), float(r.top), float(r.right), float(r.bottom)}; }
float tip_zoom(float progress) {
    return progress >= 1 ? 1.f : .972f + .028f * static_cast<float>(eased(Ease::out, progress));
}
struct TipLayout {
    float left, title_width, title_height, header_height, content_top, content_width;
};
TipLayout metrics(Canvas& canvas, const std::wstring& title, float width) {
    // A narrow monitor gets the full measure for text instead of an empty icon column.
    const float left = width >= 300 ? kIndent : kPad;
    const float title_width = std::max(1.f, width - left - kTarget - kPad);
    const float title_height = canvas.measure(title, TextStyle::headline, title_width).height;
    const float header_height = std::max(kTarget, std::ceil(title_height) + 8);
    return {left, title_width, title_height, header_height, kTop + header_height + 2,
            std::max(1.f, width - left - kPad)};
}
// Measure and draw the same paragraphs. UI Automation receives the unmodified text once.
float paragraphs(Canvas& canvas, std::wstring_view body, float width, Builder* draw = nullptr) {
    float height = 0;
    while (!body.empty()) {
        const auto end = body.find(L"\n\n");
        const auto part = body.substr(0, end);
        if (!part.empty()) {
            if (height > 0) {
                height += kParagraphGap;
                if (draw) draw->gap(kParagraphGap);
            }
            const auto style = TextStyle::callout;
            const float block = draw ? draw->text(part, style, "textSecondary", Role::none)
                                     : canvas.measure(part, style, width).height;
            // 末行只剩一个汉字和句号时，尝试收窄两字，保持行数不变。
            if (draw && part.size() > 2 && part.back() == L'。' &&
                part[part.size() - 2] >= L'\u4e00' && part[part.size() - 2] <= L'\u9fff' &&
                block > canvas.line_height(style) + 1 &&
                canvas.measure(part.substr(0, part.size() - 2), style, width).height < block - 1) {
                const float shorter = std::floor(width - 2 * canvas.font_metrics(style).size);
                if (shorter > 0 && canvas.measure(part, style, shorter).height <= block + .01f)
                    draw->scene().widgets.back().rect.right = draw->left() + shorter;
            }
            height += block;
        }
        if (end == body.npos) break;
        body.remove_prefix(end + 2);
    }
    return height;
}
}
InfoPopover::InfoPopover(HWND owner) : owner_(owner) {}
const Scene& InfoPopover::host_scene() const {
    static const Scene empty;
    return closing_ ? empty : scene_;
}
InfoPopover::~InfoPopover() {
    motion_.stop();
    if (access_) access_->disconnect();
    if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
}
bool InfoPopover::create() {
    WNDCLASSEXW wc{}; wc.cbSize = sizeof wc;
    wc.lpfnWndProc = window_proc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW); wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"", WS_POPUP | WS_CLIPCHILDREN,
        0, 0, 1, 1, owner_, nullptr, wc.hInstance, this);
    if (!hwnd_) return false;
    if (!canvas_.init() || !canvas_.attach(hwnd_, dpi_)) {
        DestroyWindow(hwnd_);
        return false;
    }
    canvas_.set_compact_type(true);
    const BOOL custom = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &custom, sizeof custom);
    access_ = std::make_unique<Accessibility>(*this);
    return true;
}
float InfoPopover::natural_height(float width) {
    const auto m = metrics(canvas_, title_, width);
    return std::ceil(m.content_top + paragraphs(canvas_, body_, m.content_width) + kPad);
}
bool InfoPopover::show(std::wstring title, std::wstring body, RECT anchor, RECT context,
                       const Palette& palette, float dpi, float text_scale, bool keyboard, bool acrylic) {
    if (!IsWindowVisible(owner_) || IsIconic(owner_)) { hide(); return false; }
    const bool scale_changed = dpi_ != dpi || text_scale_ != text_scale;
    dpi_ = dpi;
    text_scale_ = text_scale;
    if (!hwnd_ && !create()) return false;
    const bool same = title == title_ && body == body_;
    // Never move a departing explanation to a different control. The old
    // surface must be hidden before the new content is measured and painted.
    if (closing_ && (!same || scale_changed || !EqualRect(&anchor, &anchor_))) hide();
    const bool drawn = IsWindowVisible(hwnd_) != FALSE;
    const bool opening = !visible() || !same;
    const bool reverse = closing_ && drawn;
    if (opening || palette_.high_contrast != palette.high_contrast) motion_.policy(palette.high_contrast);
    if (opening) {
        closing_ = false;
        reset_actions();
        if (!reverse) scene_.layers[0].scroll = 0;
    }
    anchor_ = anchor;
    title_ = std::move(title); body_ = std::move(body); palette_ = palette;
    if (opening || scale_changed) {
        canvas_.set_dpi(dpi_);
        canvas_.set_text_scale(text_scale_);
    }
    apply_flyout_frame(hwnd_, palette_);
    const bool glass = acrylic && !palette_.high_contrast;
    if (!drawn || glass != acrylic_requested_) {
        acrylic_requested_ = glass;
        constexpr DWORD backdrop = 38;
        constexpr int transient_window = 3, none = 1;
        const MARGINS full{-1, -1, -1, -1};
        if (untinted_) set_panel_blur(hwnd_, false);
        untinted_ = glass && SUCCEEDED(DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none)) && set_panel_blur(hwnd_, true);
        if (!glass || (!untinted_ && FAILED(DwmSetWindowAttribute(hwnd_, backdrop, &transient_window, sizeof transient_window))) ||
            FAILED(DwmExtendFrameIntoClientArea(hwnd_, &full)) || !canvas_.use_backdrop(true)) {
            DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none);
            if (untinted_) set_panel_blur(hwnd_, false);
            untinted_ = false;
            canvas_.use_backdrop(false);
            const MARGINS shadow{1, 1, 1, 1};
            DwmExtendFrameIntoClientArea(hwnd_, &shadow);
        }
    }
    if (opening) SetWindowTextW(hwnd_, title_.c_str());
    MONITORINFO mi{}; mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &mi)) { hide(); return false; }
    const float scale = host_scale();
    const float width = std::min(tokens::kSizeInfoPopoverMaxWidth,
        design::size::panel_width * std::max(1.0f, text_scale));
    const float line = canvas_.line_height(TextStyle::callout);
    auto work = rect(mi.rcWork);
    const float margin = tokens::kSpaceS * scale;
    work.left += margin; work.top += margin; work.right -= margin; work.bottom -= margin;
    const auto place = [&](RECT avoid, float measure) {
        const auto minimum = metrics(canvas_, title_, measure).content_top + kPad + line;
        return place_info_popover(work, rect(anchor), rect(avoid), measure * scale,
            std::ceil(natural_height(measure) * scale) + 1, tokens::kSizeInfoPopoverMinWidth * scale,
            std::ceil(minimum * scale) + 1, margin);
    };
    auto placed = place(context, width);
    if (!placed.avoids_context) {
        // If a whole card leaves no readable space, still keep its heading and
        // nearby explanation visible. Other controls remain usable underneath.
        context.top = std::max(context.top, anchor.top - static_cast<LONG>(kPad * scale));
        context.bottom = std::min(context.bottom, anchor.bottom + static_cast<LONG>(2 * kTarget * scale));
        placed = place(context, width);
    }
    // Remeasure wrapped lines when the preferred side only fits a narrower window.
    const float fitted = (std::floor(placed.rect.right) - std::ceil(placed.rect.left)) / scale;
    if (fitted > 0 && fitted < width) placed = place(context, fitted);
    const auto r = placed.rect;
    const int x = static_cast<int>(std::ceil(r.left)), y = static_cast<int>(std::ceil(r.top));
    const int w = static_cast<int>(std::floor(r.right)) - x, h = static_cast<int>(std::floor(r.bottom)) - y;
    const float minimum_width = 2 * kPad + kTarget + line;
    const float minimum_height = metrics(canvas_, title_, w / scale).content_top + kPad + line;
    if (w / scale < minimum_width || h / scale < minimum_height) { hide(); return false; }
    RECT previous{};
    if (!opening && GetWindowRect(hwnd_, &previous) &&
        (previous.left != x || previous.top != y || previous.right != x + w || previous.bottom != y + h)) {
        interaction_.pressed.clear();
        interaction_.hovered.clear();
        if (GetCapture() == hwnd_) ReleaseCapture();
    }
    if (!SetWindowPos(hwnd_, HWND_TOP, x, y, w, h, SWP_NOACTIVATE)) { hide(); return false; }
    canvas_.refresh_text_rendering();
    // Moving the owner can reposition the tip every frame. Preserve the
    // current focus and UI Automation tree until text or geometry changes.
    if (opening || scale_changed || width_ != w / scale || height_ != h / scale)
        layout(w / scale, h / scale);
    if (opening) motion_.enter(hwnd_, kFrame, reverse);
    // The owner can move after entry has settled. Return to the latest anchor.
    pivot_ = D2D1::Point2F(std::clamp((anchor.left * .5f + anchor.right * .5f - x) / scale, 0.f, width_),
                          std::clamp((anchor.top * .5f + anchor.bottom * .5f - y) / scale, 0.f, height_));
    InvalidateRect(hwnd_, nullptr, FALSE);
    if (visible()) UpdateWindow(hwnd_);
    else show_painted(hwnd_, SW_SHOWNOACTIVATE);
    if (opening) motion_.presented();
    if (keyboard) focus_close();
    if (opening && access_) access_->live_region("info.body");
    return true;
}
void InfoPopover::layout(float width, float height) {
    const float old_scroll = scene_.layers[0].scroll;
    width_ = width; height_ = height; scene_ = Scene{};
    scene_.flyout = true;
    const auto m = metrics(canvas_, title_, width);
    const float cy = kTop + m.header_height / 2;
    Builder header(scene_, canvas_, 0, m.left, m.title_width, cy - m.title_height / 2, false);
    if (m.left == kIndent) {
        Widget icon;
        icon.kind = Kind::icon;
        icon.control = CompactControl::glyph;
        icon.icon = "f.info";
        icon.tone = "accent";
        icon.rect = D2D1::RectF(kPad, cy - 10, kPad + 20, cy + 10);
        header.add(std::move(icon));
    }
    header.text(title_, TextStyle::headline, "textPrimary", Role::heading, "info.title");
    Builder close(scene_, canvas_, 0, width - kTop - kTarget, kTarget, kTop, false);
    close.icon_button("info.close", win::widen(copy::text("action.close")), "x", [this, revision = revision_] {
        if (revision == revision_) dismiss(true);
    });
    scene_.widgets.back().control = CompactControl::button;
    scene_.layers[0].viewport = {m.left, m.content_top, width - 2, std::max(m.content_top, height - kPad)};
    Builder content(scene_, canvas_, 0, m.left, m.content_width, m.content_top);
    scene_.layers[0].content_height = paragraphs(canvas_, body_, m.content_width, &content);
    Widget body;
    body.id = "info.body";
    body.role = Role::text;
    body.name = body.text = body_;
    body.style = TextStyle::callout;
    body.live = true;
    body.rect = D2D1::RectF(m.left, m.content_top, width - kPad, content.y());
    content.add(std::move(body));
    scene_.layers[0].scroll = old_scroll; scene_.clamp_scroll(0);
    interaction_.focused = "info.close";
    if (access_) access_->structure_changed();
}
void InfoPopover::reset_actions() {
    tracking_ = false;
    ++revision_;
    interaction_ = Interaction{};
    if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
    if (access_) access_->invalidate_nodes();
}
void InfoPopover::return_focus(HWND foreground) {
    if ((foreground == owner_ || foreground == hwnd_) && IsWindowVisible(owner_) && !IsIconic(owner_) &&
        IsWindowEnabled(owner_)) {
        SetForegroundWindow(owner_); SetFocus(owner_);
    }
}
void InfoPopover::dismiss(bool restore_focus) {
    if (!visible()) return;
    if (!IsWindowVisible(owner_) || IsIconic(owner_) || canvas_.occluded()) return hide(restore_focus);
    motion_.policy(palette_.high_contrast);
    motion_.leave(hwnd_, kFrame);
    if (!motion_.running()) return hide(restore_focus);
    const HWND foreground = GetForegroundWindow();
    closing_ = true;
    reset_actions();
    SetWindowTextW(hwnd_, L"");
    if (access_) access_->structure_changed();
    if (restore_focus || foreground == hwnd_) return_focus(foreground);
    InvalidateRect(hwnd_, nullptr, FALSE);
    motion_.presented();
}
void InfoPopover::hide(bool restore_focus) {
    if (!hwnd_ || (!closing_ && !IsWindowVisible(hwnd_) && scene_.widgets.empty())) return;
    const HWND foreground = GetForegroundWindow();
    motion_.stop();
    const bool retiring = closing_;
    closing_ = true;
    if (!retiring) reset_actions();
    ShowWindow(hwnd_, SW_HIDE);
    scene_ = Scene{};
    title_.clear(); body_.clear();
    SetWindowTextW(hwnd_, L"");
    closing_ = false;
    if (!retiring && access_) access_->structure_changed();
    if (restore_focus) return_focus(foreground);
}
void InfoPopover::focus_close() {
    if (!visible()) return;
    SetForegroundWindow(hwnd_); SetFocus(hwnd_);
    interaction_.focused = "info.close"; InvalidateRect(hwnd_, nullptr, FALSE);
    access_->focus_changed("info.close");
}
std::string InfoPopover::host_focus() const {
    GUITHREADINFO focus{}; focus.cbSize = sizeof focus;
    return visible() && GetGUIThreadInfo(GetWindowThreadProcessId(hwnd_, nullptr), &focus) && focus.hwndFocus == hwnd_
        ? interaction_.focused : std::string{};
}
void InfoPopover::host_set_focus(const std::string& id) { if (id == "info.close") focus_close(); }
void InfoPopover::host_activate(const std::string& id) {
    if (id == "info.close" && host_interactive()) PostMessageW(hwnd_, kClose, revision_, 0);
}
bool InfoPopover::scroll(float dy) {
    if (!visible()) return false;
    auto& layer = scene_.layers[0];
    const float before = layer.scroll;
    layer.scroll += dy;
    scene_.clamp_scroll(0);
    if (layer.scroll != before) InvalidateRect(hwnd_, nullptr, FALSE);
    return true;
}
LRESULT CALLBACK InfoPopover::window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<InfoPopover*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) { self = static_cast<InfoPopover*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd_ = hwnd; SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self)); }
    return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}
void InfoPopover::paint_content(Canvas& canvas) {
    Interaction shown = interaction_;
    if (!hwnd_ || GetFocus() != hwnd_) shown.focused.clear();
    canvas.set_compact_type(true);
    const auto fade = motion_.opacity();
    auto background = scene_.backdrop(palette_, canvas.has_backdrop());
    if (motion_.progress() < 1) {
        canvas.set_zoom(tip_zoom(motion_.progress()), pivot_);
        if (canvas.has_backdrop()) background.a *= fade;
    }
    paint(canvas, palette_, scene_, shown, width_, height_, 0, background);
    canvas.flyout_rim(palette_, width_, height_);
    if (fade < 1 && !canvas.has_backdrop()) canvas.reveal(background, fade);
}
LRESULT InfoPopover::handle(UINT msg, WPARAM wp, LPARAM lp) {
    const auto hit = [&] {
        const float zoom = tip_zoom(motion_.progress());
        return scene_.hit(pivot_.x + (GET_X_LPARAM(lp) / host_scale() - pivot_.x) / zoom,
                          pivot_.y + (GET_Y_LPARAM(lp) / host_scale() - pivot_.y) / zoom);
    };
    const auto scroll_step = [&] {
        const auto& view = scene_.layers[0].viewport;
        return std::clamp((view.bottom - view.top) * .85f, 1.f, 44.f);
    };
    if (closing_) {
        if (msg == WM_NCHITTEST) return HTTRANSPARENT;
        if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
        if ((msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST))
            return 0;
    }
    switch (msg) {
    case kFrame:
        if (!IsWindowVisible(owner_) || IsIconic(owner_)) { hide(); return 0; }
        if (motion_.frame(wp, IsWindowVisible(hwnd_) != FALSE, canvas_)) {
            if (closing_ && motion_.progress() <= 0) { hide(); return 0; }
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (closing_) { hide(); return 0; }
        motion_.policy(palette_.high_contrast);
        if (visible()) InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_SHOWWINDOW:
        if (!wp) {
            motion_.stop();
            if (lp == SW_PARENTCLOSING) hide();
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps; BeginPaint(hwnd_, &ps);
        motion_.sample(hwnd_, kFrame, scene_, interaction_);
        const bool finished = closing_ && motion_.progress() <= 0;
        if (!finished && canvas_.begin(motion_.opacity())) {
            paint_content(canvas_);
            if (!canvas_.end()) InvalidateRect(hwnd_, nullptr, FALSE);
#ifdef SZU_VIEW_TESTING
            else ++frames_;
#endif
        }
        EndPaint(hwnd_, &ps);
        if (finished) hide();
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_SIZE: canvas_.resize(LOWORD(lp), HIWORD(lp)); return 0;
    case WM_SETFOCUS:
    case WM_KILLFOCUS:
        if (owner_ && IsWindowVisible(owner_)) InvalidateRect(owner_, nullptr, FALSE);
        InvalidateRect(hwnd_, nullptr, FALSE);
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE && reinterpret_cast<HWND>(lp) != owner_) hide();
        return 0;
    case WM_MOUSEMOVE: {
        if (!tracking_) { TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0}; tracking_ = TrackMouseEvent(&t) != FALSE; }
        const auto* w = hit();
        const std::string_view next = w ? std::string_view(w->id) : std::string_view{};
        if (interaction_.hovered != next) {
            interaction_.hovered = next;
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
    case WM_LBUTTONDOWN: {
        const auto* w = hit();
        if (w) {
            interaction_.hovered = interaction_.pressed = w->id;
            SetCapture(hwnd_);
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const auto* w = hit();
        const bool close = GetCapture() == hwnd_ && w && w->id == interaction_.pressed;
        interaction_.pressed.clear();
        if (GetCapture() == hwnd_) ReleaseCapture();
        if (close) dismiss(true);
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
    case WM_MOUSEWHEEL: scroll(-GET_WHEEL_DELTA_WPARAM(wp) / float(WHEEL_DELTA) * scroll_step()); return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE || wp == VK_RETURN || wp == VK_SPACE) {
            // 打开说明后焦点落在关闭按钮，按住启动键产生的重复消息不应关窗。
            if (!(lp & (1L << 30))) dismiss(true);
            return 0;
        }
        if (wp == VK_TAB) { focus_close(); return 0; }
        if (wp == VK_UP || wp == VK_DOWN) { scroll(wp == VK_UP ? -scroll_step() : scroll_step()); return 0; }
        if (wp == VK_PRIOR || wp == VK_NEXT) { scroll((wp == VK_PRIOR ? -1 : 1) * (scene_.layers[0].viewport.bottom - scene_.layers[0].viewport.top) * 0.85f); return 0; }
        if (wp == VK_HOME || wp == VK_END) { scroll(wp == VK_HOME ? -1e6f : 1e6f); return 0; }
        break;
    case WM_GETOBJECT: if (access_) return access_->on_get_object(wp, lp); break;
    case kClose:
        if (wp == revision_ && host_interactive()) dismiss(true);
        return 0;
    case WM_CLOSE: dismiss(true); return 0;
    case WM_DESTROY: motion_.stop(); if (access_) access_->disconnect(); return 0;
    case WM_NCDESTROY: SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0); hwnd_ = nullptr; return 0;
    default: break;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}
} // namespace szu::app
