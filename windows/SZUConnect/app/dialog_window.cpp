#include "dialog_window.hpp"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>

#include "accessibility.hpp"
#include "canvas.hpp"
#include "compact_motion.hpp"
#include "menu_flyout.hpp"
#include "scene.hpp"
#include "shared_copy.hpp"
#include "szu/win/text.hpp"
#include "szu_design.hpp"
#include "szu_frame_clock.hpp"
#include "window_frame.hpp"

namespace szu::app {
namespace {
namespace size = design::size;
constexpr wchar_t kClass[] = L"SZUConnect.Dialog.v1";
constexpr UINT kFrame = WM_APP + 91, kActivate = WM_APP + 92;
constexpr UINT_PTR kFinish = 1;
std::wstring word(const char* key) { return win::widen(copy::text(key)); }
constexpr const char *kAction = "dialog.action", *kCancel = "dialog.cancel";

// Only the paint surface outlives the modal call. A new prompt replaces it.
class DialogWindow;
thread_local std::shared_ptr<DialogWindow> departing;
#ifdef SZU_VIEW_TESTING
thread_local DialogPaintEvidence last_exit;
#endif

// 矮工作区也保留一行上下文，单次滚轮或方向键不跨过未展示的文字。
constexpr float scroll_step(float viewport, float line) {
    return std::clamp(viewport - line, 1.f, 48.f);
}
static_assert(scroll_step(32, 20) == 12 && scroll_step(53, 41) == 12 && scroll_step(240, 20) == 48);

class DialogWindow final : public AccessHost {
public:
    DialogWindow(HWND owner, DialogText text) : owner_(owner), text_(std::move(text)) {}
    ~DialogWindow() override {
        clock_.stop();
#ifdef SZU_VIEW_TESTING
        last_exit = evidence();
#endif
        if (access_) access_->disconnect();
        if (hwnd_ && IsWindow(hwnd_)) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
        }
    }

    std::optional<bool> run() {
        if (!create()) return std::nullopt;
        const HWND previous = GetFocus();
        const bool was_enabled = IsWindow(owner_) && IsWindowEnabled(owner_);
        if (was_enabled) EnableWindow(owner_, FALSE);
        const bool animate = motion_allowed();
        sample(animate ? 0 : 1);
        if (menu_style().acrylic && !palette_.high_contrast) prepare_reveal();
#ifdef SZU_VIEW_TESTING
        evidence_ = {};
        evidence_.limited = limit_motion();
#endif
        // 在解除 DWM 遮蔽前已有完整首帧，避免先露出一整块背景再淡入文字。
        InvalidateRect(hwnd_, nullptr, FALSE);
        show_painted(hwnd_, SW_SHOW);
        opened_ = motion_clock();                                      // 首帧画完才开始计时
        if (fade_ < 1 && !clock_.start(hwnd_, kFrame)) {
            sample(1);
            InvalidateRect(hwnd_, nullptr, FALSE);
            UpdateWindow(hwnd_);
        }
        SetForegroundWindow(hwnd_);
        SetFocus(hwnd_);
        access_->structure_changed();
        access_->focus_changed(shown_.focused);
        MSG msg{};
        while (!done_) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            if (got <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        // 先还原主窗口再收起自己。用户已经切换窗口时，不把焦点抢回来。
        const HWND foreground = GetForegroundWindow();
        const bool restore = hwnd_ && GetActiveWindow() == hwnd_ && (!foreground || foreground == hwnd_);
        if (hwnd_ && GetCapture() == hwnd_) ReleaseCapture();
        if (was_enabled && IsWindow(owner_)) EnableWindow(owner_, TRUE);
        const bool return_focus = restore && was_enabled && IsWindowVisible(owner_) && !IsIconic(owner_);
        if (hwnd_ && (!return_focus || !start_exit())) ShowWindow(hwnd_, SW_HIDE);
        if (return_focus && IsWindowEnabled(owner_)) {
            SetForegroundWindow(owner_);
            if ((previous == owner_ || IsChild(owner_, previous)) && IsWindowVisible(previous) && IsWindowEnabled(previous))
                SetFocus(previous);
        }
        return result_;
    }

    bool leaving() const { return exiting_ && hwnd_; }
    void finish_exit() {
        if (!leaving()) return;
        exiting_ = false;
        DestroyWindow(hwnd_);
    }

    HWND host_window() const override { return hwnd_; }
    std::wstring host_automation_id() const override { return L"SZUConnect.Dialog"; }
    const Scene& host_scene() const override { return scene_; }
    float host_scale() const override { return dpi_ / 96.f; }
    std::string host_focus() const override { return GetFocus() == hwnd_ ? shown_.focused : std::string{}; }
    bool host_interactive() const override { return hwnd_ && IsWindowVisible(hwnd_) && !done_; }
#ifdef SZU_VIEW_TESTING
    DialogPaintEvidence evidence() const {
        auto result = evidence_;
        result.clock_running = clock_.running();
        return result;
    }
    Interaction interaction_for_testing() const {
        Interaction shown = shown_;
        if (!cues_) shown.focused.clear();
        return shown;
    }
    IRawElementProviderFragment* action_for_testing() const {
        return access_ ? access_->retained_node_for_smoke(kAction) : nullptr;
    }
#endif
    void host_set_focus(const std::string& id) override { focus(id, true); }
    void host_activate(const std::string& id) override {
        if (host_interactive() && (id == kCancel || (id == kAction && !text_.action.empty())))
            PostMessageW(hwnd_, kActivate, id == kAction ? 1 : 0, 0);
    }

private:
    bool motion_allowed() const {
        return menu_style().motion && !palette_.high_contrast && !menu_style().high_contrast && !limit_motion();
    }

    void prepare_reveal() {
        // 透明与动效偏好互相独立。确认框比菜单多一层底色。
        constexpr DWORD backdrop = 38;
        constexpr int none = 1, transient = 3;
        const MARGINS glass{-1, -1, -1, -1};
        const bool blur = SUCCEEDED(DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none)) &&
                          set_panel_blur(hwnd_, true);
        if ((blur || SUCCEEDED(DwmSetWindowAttribute(hwnd_, backdrop, &transient, sizeof transient))) &&
            SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &glass)) && canvas_.use_backdrop(true)) return;
        if (blur) set_panel_blur(hwnd_, false);
        DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none);
        const MARGINS shadow{1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd_, &shadow);
    }

    bool create() {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        const bool over = IsWindow(owner_) && IsWindowVisible(owner_) && !IsIconic(owner_);
        RECT base{};
        if (over) GetWindowRect(owner_, &base);
        else {
            POINT at{};
            GetCursorPos(&at);
            base = {at.x, at.y, at.x, at.y};
        }
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        if (!GetMonitorInfoW(MonitorFromRect(&base, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
        const RECT work = monitor.rcWork;
        if (!over) base = work;
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_CONTROLPARENT, kClass, text_.title.c_str(), WS_POPUP | WS_SYSMENU,
                                (base.left + base.right) / 2, (base.top + base.bottom) / 2, 8, 8, IsWindow(owner_) ? owner_ : nullptr, nullptr, wc.hInstance, this);
        if (!hwnd_) return false;
        const auto& style = menu_style();
        const UINT dpi = GetDpiForWindow(hwnd_);
        dpi_ = dpi ? static_cast<float>(dpi) : 96.f;
        palette_ = make_palette(style.dark, style.high_contrast);
        if (!canvas_.init() || !canvas_.attach(hwnd_, dpi_)) return false;
        canvas_.set_compact_type(true);
        canvas_.set_text_scale(style.text_scale);
        canvas_.refresh_text_rendering();
        access_ = std::make_unique<Accessibility>(*this);
        apply_flyout_frame(hwnd_, palette_);
        const BOOL custom = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &custom, sizeof custom);
        const MARGINS shadow{1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd_, &shadow);
        text_scale_ = style.text_scale;
        return place(base, work);
    }
    bool place(RECT base, RECT work) {
        const float scale = host_scale(), limit = static_cast<float>(work.right - work.left) / scale - 32;
        const LONG edge = std::lround(8 * scale);
        const float max_height = static_cast<float>(work.bottom - work.top - 2 * edge) / scale;
        if (!layout(std::min(size::dialog_width * std::clamp(text_scale_, 1.f, 1.4f), limit), max_height)) return false;
        const LONG w = std::lround(width_ * scale), h = std::lround(height_ * scale);
        LONG x = (base.left + base.right - w) / 2, y = (base.top + base.bottom - h) / 2;
        x = std::clamp(x, work.left + edge, std::max(work.left + edge, work.right - edge - w));
        y = std::clamp(y, work.top + edge, std::max(work.top + edge, work.bottom - edge - h));
        return SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOACTIVATE | SWP_NOZORDER) != FALSE;
    }

    void change_dpi(UINT dpi, const RECT& suggested) {
        if (!access_ || width_ <= 0 || !dpi || static_cast<float>(dpi) == dpi_) return;
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        if (!GetMonitorInfoW(MonitorFromRect(&suggested, MONITOR_DEFAULTTONEAREST), &monitor)) {
            close(false, false);
            return;
        }
        const auto& pane = scene_.layers[0];
        const float range = pane.content_height - (pane.viewport.bottom - pane.viewport.top);
        const float fraction = range > 0 ? pane.scroll / range : 0;
        const bool pressed = !shown_.pressed.empty();
        const bool keep_action = shown_.focused == kAction && !pressed;
        shown_.pressed.clear();
        shown_.hovered.clear();
        if (pressed && GetCapture() == hwnd_) ReleaseCapture();
        dpi_ = static_cast<float>(dpi);
        canvas_.set_dpi(dpi_);
        if (!place(suggested, monitor.rcWork)) {
            // 无法显示完整操作区时按取消处理，不能把旧坐标的松手交给新窗口。
            close(false, false);
            return;
        }
        canvas_.refresh_text_rendering();
        auto& current = scene_.layers[0];
        current.scroll = fraction * std::max(0.f, current.content_height - (current.viewport.bottom - current.viewport.top));
        if (keep_action) shown_.focused = kAction;
        access_->structure_changed();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }

    bool layout(float width, float max_height) {
        constexpr float pad = 24;
        const float line = std::max(size::control_height, std::round(canvas_.line_height(TextStyle::body)) + 12);
        constexpr float separator = 1;
        const auto dismiss = word(text_.action.empty() ? "fluent.ok" : "action.cancel");
        const float needed = std::ceil(std::max(canvas_.measure(text_.action, TextStyle::body, 10000).width,
                                                 canvas_.measure(dismiss, TextStyle::body, 10000).width)) + 2 * size::button_pad;
        const float inner = width - 2 * pad, half = (inner - 8) / 2;
        const bool full = half < needed;
        const float extra = full && !text_.action.empty() ? line + 8 : 0.f;
        const float footer = separator + 2 * pad + line + extra;
        if (inner < needed || max_height < footer + line) return false;
        width_ = width;
        scene_ = Scene{};
        scene_.dialog = true;
        constexpr float body_pad = 22;
        Builder body(scene_, canvas_, 0, pad, width - 2 * pad, body_pad);
        const float title_h = body.text(text_.title, TextStyle::title, "textPrimary", Role::heading, "dialog.title");
        // 均衡多行标题的行宽，保留原文和读屏名称。
        const float title_line = canvas_.line_height(TextStyle::title);
        if (title_h > title_line + 1 && title_h <= 2 * title_line + 1 && text_.title.find(L'\n') == text_.title.npos) {
            const float target = std::ceil(canvas_.measure(text_.title, TextStyle::title, 10000).width * .55f);
            auto& title = scene_.widgets.back();
            if (target > 0 && target < body.width() && canvas_.measure(text_.title, TextStyle::title, target).height <= title_h + .01f)
                title.rect.right = title.rect.left + target;
        }
        if (!text_.body.empty()) {
            body.gap(10);
            body.text(text_.body, TextStyle::body, "textPrimary", Role::text, "dialog.body");
        }
        // 字体放大或工作区较矮时，只滚动说明，始终保留取消和确认。
        const float content = std::round(body.y() + body_pad);
        const float split = std::min(content, max_height - footer);
        height_ = split + footer;
        Widget foot;
        foot.kind = Kind::panel;
        foot.control = CompactControl::dialog_foot;
        foot.scrolls = false;
        foot.rect = D2D1::RectF(0, split, width, height_);
        scene_.widgets.push_back(std::move(foot));
        const auto add = [&](const char* id, const std::wstring& label, ButtonStyle style, float x, float dy) {
            Widget b;
            b.kind = Kind::button;
            b.control = CompactControl::button;
            b.role = Role::button;
            b.style = TextStyle::body;
            b.button = style;
            b.id = id;
            b.text = b.name = label;
            b.focusable = true;
            b.radius = size::control_radius;
            b.scrolls = false;
            b.action = [] {};
            const float y = split + separator + pad + dy;
            b.rect = D2D1::RectF(x, y, x + (full ? inner : half), y + line);
            scene_.widgets.push_back(std::move(b));
        };
        if (!text_.action.empty())
            add(kAction, text_.action, text_.primary ? ButtonStyle::primary : ButtonStyle::secondary, pad, 0);
        add(kCancel, dismiss, text_.action.empty() ? ButtonStyle::primary : ButtonStyle::secondary,
            full ? pad : pad + half + 8, extra);
        scene_.layers[0].viewport = D2D1::RectF(0, 0, width, split);
        scene_.layers[0].content_height = content;
        shown_.focused = kCancel;
        return true;
    }

    void scroll(float delta) {
        auto& layer = scene_.layers[0];
        const float previous = layer.scroll;
        layer.scroll += delta;
        scene_.clamp_scroll(0);
        if (previous != layer.scroll) InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void focus(const std::string& id, bool cues) {
        cues_ |= cues;
        shown_.focused = id;
        InvalidateRect(hwnd_, nullptr, FALSE);
        access_->focus_changed(id);
    }
    void close(bool result, bool animate = true) {
        if (done_) return;
        result_ = result;
        animate_exit_ = animate;
        done_ = true;
        PostMessageW(hwnd_, WM_NULL, 0, 0);
    }
    void sample(double progress) {
        progress_ = std::clamp(progress, 0., 1.);
        fade_ = static_cast<float>(eased(Ease::out, progress_));
    }
    bool start_exit() {
        if (!animate_exit_ || !motion_allowed() || fade_ <= .004f || paint_retry_ || !IsWindowVisible(hwnd_)) return false;
        // Release the modal decision immediately. Even a queued Invoke or a
        // duplicate key cannot interact with the retiring native surface.
        access_->disconnect();
        if (!hwnd_) return false;
        SetWindowLongPtrW(hwnd_, GWL_EXSTYLE, GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT);
        EnableWindow(hwnd_, FALSE);
        if (!hwnd_ || IsWindowEnabled(hwnd_) || !SetTimer(hwnd_, kFinish, 400, nullptr) || !clock_.start(hwnd_, kFrame))
            return false;
        reverse_from_ = progress_;  // Reverse from the last presented frame, even mid-reveal.
        opened_ = motion_clock();
        exiting_ = true;
#ifdef SZU_VIEW_TESTING
        evidence_.exiting = true;
        evidence_.exit_from = fade_;
#endif
        return true;
    }
    bool paint_content() {
        const bool animate = motion_allowed();
        if (!animate) sample(exiting_ ? 0 : 1);
        if (!canvas_.begin(fade_)) return false;
        feel_.begin(motion_clock(), animate);
        for (auto& w : scene_.widgets) {
            w.look = {};
            if (w.control == CompactControl::button) {
                const bool hot = w.id == shown_.hovered;
                feel_.feel(w.id, hot, hot && w.id == shown_.pressed, -1, w.look);
            }
        }
        const bool more = feel_.end();
        Interaction shown = shown_;
        if (!cues_) shown.focused.clear();
        canvas_.set_zoom(zoom(), D2D1::Point2F(width_ / 2, height_ / 2));
        auto background = scene_.backdrop(palette_, canvas_.has_backdrop());
        if (canvas_.has_backdrop()) background.a *= fade_;
        paint(canvas_, palette_, scene_, shown, width_, height_, 0, background);
        canvas_.flyout_rim(palette_, width_, height_);
        // 实色回退也整帧合成，焦点圈、滚动条和按钮不会早于文字出现。
        if (!canvas_.has_backdrop() && fade_ < 1) canvas_.reveal(background, fade_);
        const bool painted = canvas_.end();
#ifdef SZU_VIEW_TESTING
        if (painted) {
            if (evidence_.frames++ == 0) {
                evidence_.first_opacity = fade_;
                evidence_.first_zoom = zoom();
                evidence_.first_background = background.a;
                evidence_.composed = canvas_.has_backdrop();
            } else if (exiting_) {
                ++evidence_.exit_frames;
                if (evidence_.opacity < fade_ || evidence_.zoom > zoom()) evidence_.monotonic = false;
            } else if (evidence_.opacity > fade_ || evidence_.zoom < zoom()) evidence_.monotonic = false;
            evidence_.opacity = fade_;
            evidence_.zoom = zoom();
            evidence_.background = background.a;
        }
#endif
        if (!exiting_ && fade_ >= 1) {
            if (more && !clock_.running()) clock_.start(hwnd_, kFrame);
            if (!more && clock_.running()) clock_.stop();
        }
        return painted;
    }
    float zoom() const { return 1.f + .05f * (1.f - fade_); }
    const Widget* hit(POINT p) const {
        const auto local = [this](LONG pixel, float extent) {
            return extent / 2 + (static_cast<float>(pixel) / host_scale() - extent / 2) / zoom();
        };
        return scene_.hit(local(p.x, width_), local(p.y, height_));
    }
    const Widget* hit(LPARAM p) const { return hit(POINT{GET_X_LPARAM(p), GET_Y_LPARAM(p)}); }

    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<DialogWindow*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        // DestroyWindow can synchronously re-enter the procedure through WM_NCDESTROY.
        [[maybe_unused]] const auto keep_alive = self && departing.get() == self ? departing : nullptr;
        return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCLBUTTONDBLCLK ||
            (msg == WM_SYSCOMMAND && (wp & 0xfff0) == SC_MAXIMIZE)) return 0;
        if (done_) {
            if (msg == WM_NCHITTEST) return HTTRANSPARENT;
            if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
            if (msg == WM_GETOBJECT || msg == kActivate || (msg >= WM_KEYFIRST && msg <= WM_KEYLAST) ||
                (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST)) return 0;
            if (exiting_ && ((msg == WM_TIMER && wp == kFinish) || msg == WM_CLOSE || msg == WM_DPICHANGED ||
                             msg == WM_SETTINGCHANGE || msg == WM_DISPLAYCHANGE || msg == WM_THEMECHANGED ||
                             msg == WM_ENDSESSION || msg == WM_CANCELMODE)) {
                finish_exit();
                return 0;
            }
        }
        switch (msg) {
            case WM_PAINT: {
                PAINTSTRUCT ps;
                BeginPaint(hwnd_, &ps);
                const bool painted = width_ <= 0 || height_ <= 0 || paint_content();
                EndPaint(hwnd_, &ps);
                if (!painted && exiting_) finish_exit();
                else if (painted) paint_retry_ = false;
                else if (!std::exchange(paint_retry_, true)) InvalidateRect(hwnd_, nullptr, FALSE);
                else close(false, false); // 设备目标无法重建时，不能留一个空白模态窗口锁住母窗。
                return 0;
            }
            case kFrame: {
                if (!clock_.accept(wp)) return 0;
                if (exiting_ && (!motion_allowed() || !IsWindowVisible(hwnd_) || !IsWindowVisible(owner_) || IsIconic(owner_))) {
                    finish_exit();
                    return 0;
                }
                const auto elapsed = (motion_clock() - opened_) / design::time::dialog;
                if (exiting_ || fade_ < 1) sample(exiting_ ? reverse_from_ - elapsed : elapsed);
                InvalidateRect(hwnd_, nullptr, FALSE);
                UpdateWindow(hwnd_);
                if (exiting_ && progress_ <= 0) finish_exit();
                return 0;
            }
            case kActivate: if (host_interactive()) close(wp == 1 && !text_.action.empty()); return 0;
            case WM_ERASEBKGND: {
                if (canvas_.has_backdrop()) return 1;
                RECT r{};
                GetClientRect(hwnd_, &r);
                // 与 Direct2D 清屏一致。高对比下角色默认值是前景色，不能用来擦底。
                SetDCBrushColor(reinterpret_cast<HDC>(wp), to_colorref(scene_.backdrop(palette_, false)));
                FillRect(reinterpret_cast<HDC>(wp), &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                return 1;
            }
            case WM_SIZE: canvas_.resize(LOWORD(lp), HIWORD(lp)); return 0;
            case WM_DPICHANGED:
                if (lp) change_dpi(HIWORD(wp), *reinterpret_cast<const RECT*>(lp));
                return 0;
            case WM_NCHITTEST: {                                        // 上半部分可以拖走，挡住别的东西时方便挪开
                const LRESULT area = DefWindowProcW(hwnd_, msg, wp, lp);
                POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd_, &p);
                return area == HTCLIENT && !hit(p) ? HTCAPTION : area;
            }
            case WM_MOUSEMOVE: {
                if (!tracking_) {
                    TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
                    tracking_ = TrackMouseEvent(&t) != FALSE;
                }
                const auto* w = hit(lp);
                const std::string id = w ? w->id : "";
                if (id != shown_.hovered) {
                    shown_.hovered = id;
                    InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return 0;
            }
            case WM_MOUSELEAVE:
                tracking_ = false;
                shown_.hovered.clear();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            case WM_LBUTTONDOWN: {
                if (fade_ <= .004f) return 0;
                const auto* w = hit(lp);
                shown_.pressed = w ? w->id : "";
                if (w) {
                    shown_.hovered = w->id;
                    // 用户已转向取消，即使随后拖出松开，回车也不应继续执行原动作。
                    if (w->id == kCancel && shown_.focused != kCancel) focus(kCancel, false);
                    SetCapture(hwnd_);
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            case WM_LBUTTONUP: {
                const auto* w = hit(lp);
                const bool same = GetCapture() == hwnd_ && w && w->id == shown_.pressed;
                shown_.pressed.clear();
                if (GetCapture() == hwnd_) ReleaseCapture();
                InvalidateRect(hwnd_, nullptr, FALSE);
                if (same) close(w->id == kAction);
                return 0;
            }
            case WM_CANCELMODE:
                shown_.pressed.clear();
                InvalidateRect(hwnd_, nullptr, FALSE);
                break; // Let DefWindowProc cancel an active native title drag as well.
            case WM_CAPTURECHANGED:
                shown_.pressed.clear();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            case WM_MOUSEWHEEL: {
                const auto& view = scene_.layers[0].viewport;
                const float step = scroll_step(view.bottom - view.top, canvas_.line_height(TextStyle::body));
                scroll(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA * step);
                return 0;
            }
            case WM_KEYDOWN: {
                const auto& layer = scene_.layers[0];
                const float viewport = layer.viewport.bottom - layer.viewport.top;
                const float line = canvas_.line_height(TextStyle::body);
                const float page = std::max(1.f, viewport - line);
                if (wp == VK_ESCAPE) close(false);
                else if (wp == VK_RETURN || wp == VK_SPACE) close(shown_.focused == kAction);
                else if (wp == VK_HOME || wp == VK_END) scroll(wp == VK_HOME ? -layer.content_height : layer.content_height);
                else if (wp == VK_PRIOR || wp == VK_NEXT) scroll(wp == VK_PRIOR ? -page : page);
                else if (wp == VK_UP || wp == VK_DOWN) scroll((wp == VK_UP ? -1.f : 1.f) * scroll_step(viewport, line));
                else if (wp == VK_TAB && !text_.action.empty()) focus(shown_.focused == kAction ? kCancel : kAction, true);
                else if ((wp == VK_LEFT || wp == VK_RIGHT) && !text_.action.empty())
                    focus(wp == VK_LEFT ? kAction : kCancel, true);
                else break;
                return 0;
            }
            case WM_GETOBJECT: if (access_) return access_->on_get_object(wp, lp); break;
            case WM_CLOSE: close(false); return 0;
            case WM_QUERYENDSESSION:
                if (exiting_) finish_exit();
                else close(false, false);
                return TRUE;
            case WM_ENDSESSION: if (wp) close(false, false); return 0;
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
                hwnd_ = nullptr;
                done_ = true;
                if (departing.get() == this) departing.reset();
                return 0;
            default: break;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

    HWND owner_, hwnd_ = nullptr;
    DialogText text_;
    Canvas canvas_;
    Scene scene_;
    Interaction shown_;
    Palette palette_ = make_palette(false, false);
    std::unique_ptr<Accessibility> access_;
    WidgetMotion feel_;
    design::FrameClock clock_;
    float dpi_ = 96, text_scale_ = 1, width_ = 0, height_ = 0, fade_ = 1;
    double opened_ = 0, progress_ = 1, reverse_from_ = 1;
#ifdef SZU_VIEW_TESTING
    DialogPaintEvidence evidence_;
#endif
    bool cues_ = false, tracking_ = false, done_ = false, result_ = false;
    bool paint_retry_ = false, animate_exit_ = false, exiting_ = false;
};
}  // namespace

#ifdef SZU_VIEW_TESTING
bool save_popup_for_testing(HWND window, const Scene& scene, const Interaction& shown, const wchar_t* filename);
DialogPaintEvidence dialog_paint_for_testing(HWND window) {
    if (!window) return last_exit;
    const auto* dialog = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return dialog ? dialog->evidence() : DialogPaintEvidence{};
}
IRawElementProviderFragment* dialog_action_for_testing(HWND window) {
    const auto* dialog = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return dialog ? dialog->action_for_testing() : nullptr;
}
bool save_dialog_for_testing(HWND window, const wchar_t* filename) {
    const auto* dialog = reinterpret_cast<DialogWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return dialog && save_popup_for_testing(window, dialog->host_scene(), dialog->interaction_for_testing(), filename);
}
#endif

bool confirm_dialog(HWND owner, const DialogText& text) {
    if (departing) {
        auto old = std::move(departing);
        old->finish_exit();
    }
    auto window = std::make_shared<DialogWindow>(owner, text);
    if (const auto answer = window->run()) {
        if (window->leaving()) departing = std::move(window);
        return *answer;
    }
    const UINT kind = text.action.empty() ? MB_OK : MB_YESNO | MB_DEFBUTTON2;
    return MessageBoxW(owner, text.body.c_str(), text.title.c_str(), kind | MB_SETFOREGROUND) == IDYES;
}

}  // namespace szu::app
