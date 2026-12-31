#include "menu_flyout.hpp"

#include <dwmapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "accessibility.hpp"
#include "canvas.hpp"
#include "compact_motion.hpp"
#include "scene.hpp"
#include "szu_design.hpp"
#include "szu_frame_clock.hpp"
#include "szu_kit.hpp"
#include "window_frame.hpp"

namespace szu::app {
namespace {
namespace size = design::size;

constexpr wchar_t kClass[] = L"SZUConnect.Menu.v1";
constexpr UINT kFrame = WM_APP + 81, kActivate = WM_APP + 82;
constexpr UINT_PTR kWatch = 1;

MenuStyle g_style;
struct Anchor { HWND window; RECT rect; bool combo, keyboard, leading; };
std::optional<Anchor> g_anchor;
bool g_open = false;

#ifdef SZU_VIEW_TESTING
thread_local std::optional<DWORD> test_foreground_process;
#endif

bool foreground_is_other_app() {
#ifdef SZU_VIEW_TESTING
    if (test_foreground_process) return *test_foreground_process != GetCurrentProcessId();
#endif
    const HWND window = GetForegroundWindow();
    if (!window) return false;
    DWORD id = 0;
    GetWindowThreadProcessId(window, &id);
    return id != GetCurrentProcessId();
}

struct Item {
    UINT id = 0;
    std::wstring text, key;
    const char* glyph = nullptr;
    bool enabled = true, checked = false, separator = false, header = false;
};

/// 只认得文字、分隔线、勾选和禁用。遇到子菜单、自绘项或位图就交回系统。
bool read(HMENU menu, std::vector<Item>& out) {
    const int count = GetMenuItemCount(menu);
    if (count <= 0) return false;
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW info{};
        info.cbSize = sizeof info;
        info.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_ID | MIIM_SUBMENU | MIIM_DATA | MIIM_STRING;
        if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info) || info.hSubMenu || (info.fType & (MFT_OWNERDRAW | MFT_BITMAP))) return false;
        Item item;
        if (info.fType & MFT_SEPARATOR) {
            item.separator = true;
            out.push_back(std::move(item));
            continue;
        }
        std::wstring text(info.cch + 1, L'\0');
        info.dwTypeData = text.data();
        info.cch = static_cast<UINT>(text.size());
        info.fMask = MIIM_STRING;
        if (!GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info)) return false;
        text.resize(info.cch);
        if (const auto tab = text.find(L'\t'); tab != std::wstring::npos) {
            item.key = text.substr(tab + 1);
            text.resize(tab);
        }
        for (std::size_t at = 0; (at = text.find(L'&', at)) != std::wstring::npos; ++at) text.erase(at, 1);
        info.fMask = MIIM_STATE | MIIM_ID | MIIM_DATA;
        GetMenuItemInfoW(menu, static_cast<UINT>(i), TRUE, &info);
        item.text = std::move(text);
        item.id = info.wID;
        item.enabled = !(info.fState & (MFS_DISABLED | MFS_GRAYED));
        item.checked = (info.fState & MFS_CHECKED) != 0;
        item.header = !item.enabled && !item.id;                       // 编号为 0 的禁用项是一行说明
        item.glyph = reinterpret_cast<const char*>(info.dwItemData);
        out.push_back(std::move(item));
    }
    return true;
}

D2D1_COLOR_F menu_background(const Scene& scene, const Palette& palette, bool acrylic, float opacity) {
    auto tint = scene.backdrop(palette, acrylic);
    // 玻璃上方的罩色和文字一起淡入。实色回退始终盖住下层。
    if (acrylic && !palette.high_contrast) tint.a *= opacity;
    return tint;
}

// 菜单行之间只有 2 DIP。通用按钮的外焦点环会碰到邻行和窗口圆角。
void paint_menu(Canvas& canvas, const Palette& palette, const Scene& scene, const Interaction& state,
                float width, float height, float opacity = 1.f) {
    paint(canvas, palette, scene, Interaction{state.hovered, state.pressed, {}}, width, height, 0,
          menu_background(scene, palette, canvas.has_backdrop(), opacity));
    canvas.flyout_rim(palette, width, height, opacity);
    const auto* item = scene.find(state.focused);
    if (!item || !item->focusable || !item->enabled || item->look.alpha <= 0) return;
    const auto rect = scene.visible_rect(*item);
    const float gutter = scene.layers[0].content_height > height + 1 ? size::menu_item_margin_x : 0.f;
    const design::Rect ring{rect.left, rect.top + item->look.dy, rect.right - rect.left - gutter, rect.bottom - rect.top};
    auto& kit = canvas.kit(palette);
    kit.set_alpha(item->look.alpha);
    kit.border(ring, size::control_radius, kit.colors().focus, size::focus_outer);
    if (item->checked && item->group == "combo") {
        // 当前值的标记位于内描边上方，两者可以同时辨认。
        kit.fill({ring.x, ring.y + (ring.h - size::accent_bar_h) / 2, size::accent_bar_w, size::accent_bar_h},
                 size::accent_bar_w / 2, kit.colors().accent);
    }
    kit.set_alpha(1);
}

class MenuFlyout final : public AccessHost {
public:
    MenuFlyout(HWND owner, std::vector<Item> items, std::optional<Anchor> anchor) : owner_(owner), items_(std::move(items)), anchor_(anchor) {}
    ~MenuFlyout() override {
        clock_.stop();
        if (access_) access_->disconnect();
        if (hwnd_ && IsWindow(hwnd_)) DestroyWindow(hwnd_);
    }

    /// 返回 nullopt 表示没能建起来，由调用处退回系统菜单。
    std::optional<UINT> run(UINT flags, POINT at) {
        if (!create(at) || !place(flags, at)) return std::nullopt;
        GetCursorPos(&pointer_);
        const bool keyboard = anchor_ ? anchor_->keyboard : false;
        if (keyboard) move(+1, true);
        const double start = motion_clock();
        opened_ = start;
        moving_ = g_style.motion && !limit_motion() && clock_.start(hwnd_, kFrame);
        step(start);
        show_painted(hwnd_, SW_SHOWNOACTIVATE);
        opened_ = motion_clock();                                      // 首帧可能要建设备、编译着色器，画完才开始计时，动画才不会被吃掉一截
        SetCapture(hwnd_);
        SetTimer(hwnd_, kWatch, 120, nullptr);
        access_->structure_changed();
        access_->raise(UIA_MenuOpenedEventId);
        if (keyboard) access_->focus_changed(shown_.hovered);
        MSG msg{};
        while (!done_) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            if (got <= 0) break;
            if (msg.message >= WM_KEYFIRST && msg.message <= WM_KEYLAST) {
                on_key(msg);
                continue;
            }
            // 非激活菜单保留原控件焦点。系统把滚轮发给焦点窗口时，不让下面的设置页跟着滚。
            if (msg.message == WM_MOUSEWHEEL && (msg.hwnd == owner_ || IsChild(owner_, msg.hwnd))) {
                handle(msg.message, msg.wParam, msg.lParam);
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (GetCapture() == hwnd_) ReleaseCapture();
        KillTimer(hwnd_, kWatch);
        ShowWindow(hwnd_, SW_HIDE);
        access_->raise(UIA_MenuClosedEventId);
        return result_;
    }

    HWND host_window() const override { return hwnd_; }
    std::wstring host_automation_id() const override { return L"SZUConnect.Menu"; }
    const Scene& host_scene() const override { return scene_; }
    float host_scale() const override { return dpi_ / 96.f; }
    std::string host_focus() const override { return shown_.hovered; }
#ifdef SZU_VIEW_TESTING
    const Interaction& interaction_for_testing() const { return shown_; }
    IRawElementProviderFragment* node_for_testing(std::size_t index) const {
        return access_ ? access_->retained_node_for_smoke(name_of(index)) : nullptr;
    }
    bool bounds_for_testing(POINT point) const {
        const auto* item = scene_.hit(point.x / host_scale(), point.y / host_scale());
        if (!item || !access_) return false;
        auto* node = access_->retained_node_for_smoke(item->id);
        if (!node) return false;
        UiaRect visible{};
        const auto hr = node->get_BoundingRectangle(&visible);
        node->Release();
        RECT box{};
        if (FAILED(hr) || !GetWindowRect(hwnd_, &box) || !ClientToScreen(hwnd_, &point)) return false;
        return visible.left <= point.x && point.x < visible.left + visible.width &&
               visible.top <= point.y && point.y < visible.top + visible.height &&
               visible.top >= box.top && visible.top + visible.height <= box.bottom + .01;
    }
    float seek_for_testing(double t, bool acrylic) {
        layout_frame(t);
        RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        return menu_background(scene_, palette_, acrylic, fade_).a;
    }
#endif
    bool host_interactive() const override { return hwnd_ && IsWindowVisible(hwnd_) && !done_ && owner_ready(); }
    void host_set_focus(const std::string& id) override {
        const auto i = index_of(id);
        if (!i || !host_interactive() || !scene_.widgets[*i].focusable) return;
        cancel_press();
        shown_.focused = shown_.hovered = id;
        reveal(*i);
        InvalidateRect(hwnd_, nullptr, FALSE);
        access_->focus_changed(id);
    }
    void host_activate(const std::string& id) override {               // 读屏可能正在遍历，推迟到消息循环里做
        if (const auto i = index_of(id); i && host_interactive()) PostMessageW(hwnd_, kActivate, *i, 0);
    }

private:
    bool owner_ready() const {
        // 托盘右键可以在主窗隐藏时打开；由控件弹出的菜单不能脱离已失效的宿主。
        return IsWindow(owner_) && IsWindowEnabled(owner_) &&
               (!anchor_ || (IsWindowVisible(owner_) && !IsIconic(owner_)));
    }
    static std::string name_of(std::size_t i) { return "menu." + std::to_string(i); }
    std::optional<std::size_t> index_of(const std::string& id) const {
        if (!id.starts_with("menu.")) return std::nullopt;
        const auto i = static_cast<std::size_t>(std::strtoul(id.c_str() + 5, nullptr, 10));
        return i < items_.size() ? std::optional(i) : std::nullopt;
    }

    bool create(POINT at) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof wc;
        wc.lpfnWndProc = proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        // 先在目标屏幕上建一个小窗口，拿到那块屏幕的缩放
        const POINT origin = anchor_ ? POINT{anchor_->rect.left, anchor_->rect.top} : at;
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP, origin.x, origin.y, 8, 8, owner_, nullptr, wc.hInstance, this);
        if (!hwnd_) return false;
        const UINT dpi = GetDpiForWindow(hwnd_);
        dpi_ = dpi ? static_cast<float>(dpi) : 96.f;
        palette_ = make_palette(g_style.dark, false);
        if (!canvas_.init() || !canvas_.attach(hwnd_, dpi_)) return false;
        canvas_.set_compact_type(true);
        canvas_.set_text_scale(g_style.text_scale);
        canvas_.refresh_text_rendering();
        access_ = std::make_unique<Accessibility>(*this);
        apply_flyout_frame(hwnd_, palette_);
        // 窗口已自行展开，减少动态时则直接就位，都不再叠加系统的窗口过渡。
        const BOOL custom = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &custom, sizeof custom);
        constexpr DWORD backdrop = 38;
        constexpr int transient_window = 3, none = 1;
        if (g_style.acrylic && !palette_.high_contrast) {
            const MARGINS glass{-1, -1, -1, -1};
            const bool blur = SUCCEEDED(DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none)) && set_panel_blur(hwnd_, true);
            acrylic_ = (blur || SUCCEEDED(DwmSetWindowAttribute(hwnd_, backdrop, &transient_window, sizeof transient_window))) &&
                       SUCCEEDED(DwmExtendFrameIntoClientArea(hwnd_, &glass)) && canvas_.use_backdrop(true);
        }
        if (!acrylic_) {
            set_panel_blur(hwnd_, false);
            // DWM 可能已经接受了背景类型，扩展边框或透明绘制目标却失败了。
            // 保留系统阴影，明确撤销半途启用的背景，避免新露出的边缘仍透出桌面。
            DwmSetWindowAttribute(hwnd_, backdrop, &none, sizeof none);
            const MARGINS shadow{1, 1, 1, 1};
            DwmExtendFrameIntoClientArea(hwnd_, &shadow);
        }
        return true;
    }

    bool place(UINT flags, POINT at) {
        const float scale = host_scale();
        // 有当前值的下拉框，菜单盖住原来的框；没有当前值的（例如“常用网址”）在框下面打开
        const bool combo = anchor_ && anchor_->combo && std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.checked; });
        pick_ = combo;
        lead_ = !combo && std::any_of(items_.begin(), items_.end(), [](const Item& i) { return i.checked || i.glyph; });
        const auto text = [&](const std::wstring& s, TextStyle style) { return s.empty() ? 0.f : std::ceil(canvas_.measure(s, style, 10000).width); };
        const float line = canvas_.line_height(TextStyle::body), row = std::max(size::menu_item, std::round(line) + 12);
        float widest = 0;
        for (const auto& i : items_) {
            if (i.separator) continue;
            if (i.header) widest = std::max(widest, text(i.text, TextStyle::caption) + 2 * size::menu_text_pad);
            else widest = std::max(widest, text(i.text, TextStyle::body) + (i.key.empty() ? 0 : 32 + text(i.key, TextStyle::caption)) + 2 * size::menu_text_pad + (lead_ ? size::menu_icon_column : 0));
        }
        float width = std::max(anchor_ && anchor_->combo ? static_cast<float>(anchor_->rect.right - anchor_->rect.left) / scale + 2 * size::menu_item_margin_x : size::menu_min_width,
                               std::ceil(widest) + 2 * size::menu_item_margin_x + 2);
        MONITORINFO monitor{};
        monitor.cbSize = sizeof monitor;
        const HMONITOR screen = anchor_ ? MonitorFromRect(&anchor_->rect, MONITOR_DEFAULTTONEAREST) : MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
        if (!GetMonitorInfoW(screen, &monitor)) return false;
        const RECT work = monitor.rcWork;
        width = std::min(width, static_cast<float>(work.right - work.left) / scale - 16);

        // 合并相邻块的垂直外边距，分隔线两侧各保留一份。
        scene_ = Scene{};
        scene_.menu = true;
        float y = size::menu_pad_y;
        std::optional<float> selected;
        for (std::size_t i = 0; i < items_.size(); ++i) {
            const auto& item = items_[i];
            Widget w;
            w.scrolls = true;
            if (item.separator) {
                w.kind = Kind::panel;
                w.control = CompactControl::menu_line;
                y += size::menu_item_margin_y;
                w.rect = D2D1::RectF(0, y, width, y + 1);
                y += 1;
            } else {
                y += size::menu_item_margin_y;
                const float h = item.header ? std::max(24.f, canvas_.line_height(TextStyle::caption) + 8) : row;
                w.kind = Kind::button;
                w.control = CompactControl::menu_item;
                w.role = item.header ? Role::text : Role::menu_item;
                w.id = name_of(i);
                w.text = item.text;
                w.detail = item.key;
                w.name = item.text;
                w.style = item.header ? TextStyle::caption : TextStyle::body;
                w.icon = item.glyph ? item.glyph : "";
                w.checked = item.checked;
                w.compact = lead_ && !item.header;
                w.group = combo ? "combo" : "";
                w.enabled = item.enabled;
                w.focusable = item.enabled;
                w.action = [] {};
                w.rect = D2D1::RectF(size::menu_item_margin_x, y, width - size::menu_item_margin_x, y + h);
                if (item.checked) selected = y;
                y += h;
            }
            scene_.widgets.push_back(std::move(w));
        }
        y += size::menu_item_margin_y + size::menu_pad_y;
        const LONG gap = std::lround(4 * scale), edge = std::lround(8 * scale);
        LONG limit = work.bottom - work.top - 2 * edge;
        if (anchor_ && !combo) {
            // 两边都放不下时，留在空间更大的一侧滚动，不要夹紧到触发按钮上。
            const LONG above = anchor_->rect.top - gap - work.top - edge;
            const LONG below = work.bottom - edge - anchor_->rect.bottom - gap;
            from_below_ = std::lround(y * scale) > below && above > below;
            const LONG room = from_below_ ? above : below;
            if (room >= std::lround((row + 8) * scale)) limit = std::min(limit, room);
        }
        if (limit < 1 || width <= 0) return false;
        const float height = std::min(y, static_cast<float>(limit) / scale);
        width_ = width;
        scene_.layers[0].viewport = D2D1::RectF(0, 0, width, height);
        scene_.layers[0].content_height = y;
        const LONG w = std::lround(width * scale), h = std::lround(height * scale);
        RECT r{};
        if (combo) {                                                    // 选中项正好盖住下拉框
            // 行尾菜单右对齐，超出控件的部分向左展开。
            const LONG margin = std::lround(size::menu_item_margin_x * scale);
            r.left = w > anchor_->rect.right - anchor_->rect.left + 2 * margin + 1 ? anchor_->rect.right + margin - w : anchor_->rect.left - margin;
            r.top = anchor_->rect.top + (anchor_->rect.bottom - anchor_->rect.top - std::lround(row * scale)) / 2 - std::lround(selected.value_or(size::menu_pad_y + size::menu_item_margin_y) * scale);
        } else if (anchor_) {
            const LONG middle = (anchor_->rect.left + anchor_->rect.right) / 2;
            const bool right = !anchor_->leading && ((flags & TPM_RIGHTALIGN) || anchor_->combo ||
                (anchor_->rect.right - anchor_->rect.left <= std::lround(48 * scale) && middle > (work.left + work.right) / 2 - w));
            r.left = right ? anchor_->rect.right - w : anchor_->rect.left;
            r.top = from_below_ ? anchor_->rect.top - gap - h : anchor_->rect.bottom + gap;
        } else {
            r.left = flags & TPM_RIGHTALIGN ? at.x - w : flags & TPM_CENTERALIGN ? at.x - w / 2 : at.x;
            r.top = flags & TPM_BOTTOMALIGN ? at.y - h : flags & TPM_VCENTERALIGN ? at.y - h / 2 : at.y;
            from_below_ = (flags & TPM_BOTTOMALIGN) != 0;
            if (r.top + h > work.bottom - edge && at.y - h >= work.top + edge) {
                r.top = at.y - h;
                from_below_ = true;
            }
        }
        r.left = std::clamp(r.left, work.left + edge, std::max(work.left + edge, work.right - edge - w));
        const LONG requested_top = r.top;
        r.top = std::clamp(r.top, work.top + edge, std::max(work.top + edge, work.bottom - edge - h));
        frame_ = {r.left, r.top, r.left + w, r.top + h};
        if (combo) {
            // 超长列表被工作区截短时，先滚到当前行，再按它的可见位置取动画起点。
            auto& layer = scene_.layers[0];
            layer.scroll = static_cast<float>(r.top - requested_top) / scale;
            scene_.clamp_scroll(0);
            const LONG top = std::clamp(frame_.top + std::lround((selected.value_or(4) - layer.scroll) * scale), frame_.top, frame_.bottom - 1);
            seed_ = {frame_.left, top, frame_.right, std::min(frame_.bottom, top + std::lround(row * scale))};
        } else {
            const LONG part = std::max(1L, std::lround(h * .38));
            seed_ = from_below_ ? RECT{frame_.left, frame_.bottom - part, frame_.right, frame_.bottom} : RECT{frame_.left, frame_.top, frame_.right, frame_.top + part};
        }
        return true;
    }

    /// 从锚点那一侧长出来：窗口边框变大，内容钉在最终位置不动，只在开头淡入。
    void step(double now) {
        layout_frame(moving_ ? std::clamp((now - opened_) / design::time::menu, 0.0, 1.0) : 1.0);
    }
    void layout_frame(double t) {
        const double e = eased(Ease::out, t);
        const auto mix = [e](LONG a, LONG b) { return std::lround(a + (b - a) * e); };
        // 裁切区域向外延伸 40 DIP 以容纳阴影，窗口尺寸不变。
        const LONG shadow = std::lround(40 * host_scale());
        const RECT r{frame_.left, std::max(frame_.top, mix(seed_.top, frame_.top - shadow)),
                     frame_.right, std::min(frame_.bottom, mix(seed_.bottom, frame_.bottom + shadow))};
        fade_ = static_cast<float>(eased(Ease::out, std::min(1., t / .4)));
        lift_ = static_cast<float>(frame_.top - r.top) / host_scale() + (pick_ ? 0.f : (from_below_ ? 10.f : -10.f) * static_cast<float>(1 - e));
        SetWindowPos(hwnd_, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        settled_ = t >= 1;
    }

    void paint_content() {
        const double now = motion_clock();
        const bool animate = g_style.motion && !limit_motion();
        feel_.begin(now, animate);
        for (auto& w : scene_.widgets) {
            w.look = {};
            if (w.control == CompactControl::menu_item) {
                const bool hot = w.enabled && w.id == shown_.hovered;
                feel_.feel(w.id, hot, hot && w.id == shown_.pressed, -1, w.look);
            }
            w.look.dy += lift_;
            w.look.alpha *= fade_;
        }
        const bool more = feel_.end();
        paint_menu(canvas_, palette_, scene_, shown_, width_, static_cast<float>(frame_.bottom - frame_.top) / host_scale(), fade_);
        if ((more || !settled_) && animate && !clock_.running()) moving_ |= clock_.start(hwnd_, kFrame);
        if (!more && settled_ && clock_.running()) clock_.stop();
    }

    const Widget* hit(LPARAM point) const {
        // Scene::contains_widget 会按已画出的 look.dy 反算一次，包括窗口向上生长时的偏移。
        const float x = static_cast<float>(GET_X_LPARAM(point)) / host_scale(), y = static_cast<float>(GET_Y_LPARAM(point)) / host_scale();
        const auto* w = scene_.hit(x, y);
        return w && w->role == Role::menu_item ? w : nullptr;
    }
    bool inside(LPARAM point) const {
        RECT r{};
        GetClientRect(hwnd_, &r);
        return PtInRect(&r, {GET_X_LPARAM(point), GET_Y_LPARAM(point)}) != FALSE;
    }
    void hover(const std::string& id, bool keyboard = false) {
        if (shown_.hovered == id && keyboard == !shown_.focused.empty()) return;
        shown_.focused = keyboard ? id : std::string{};
        shown_.hovered = id;
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
    void close(UINT result) {
        if (done_) return;
        result_ = result;
        done_ = true;
        PostMessageW(hwnd_, WM_NULL, 0, 0);
    }
    void choose(const std::string& id) {
        if (!host_interactive()) return close(0);
        if (const auto i = index_of(id); i && items_[*i].enabled) close(items_[*i].id);
    }
    void cancel_press() {
        release_ = 0;
        shown_.pressed.clear();
    }
    void move(int delta, bool fresh = false, bool boundary = false) {
        cancel_press();
        const int count = static_cast<int>(items_.size());
        const auto current = boundary ? std::nullopt : index_of(shown_.hovered);
        int i = current ? static_cast<int>(*current) : delta > 0 ? -1 : count;
        // 从控件打开的筛选菜单和下拉框都从当前项走。托盘右键菜单仍从首尾开始。
        for (int k = 0; !boundary && !current && k < count; ++k) {
            const auto& item = items_[static_cast<std::size_t>(k)];
            if (!item.checked || !item.enabled) continue;
            if (fresh) {
                reveal(static_cast<std::size_t>(k));
                return hover(name_of(static_cast<std::size_t>(k)), true);
            }
            if (anchor_) i = k;
            break;
        }
        for (int n = 0; n < count; ++n) {
            i = (i + delta + count) % count;
            const auto& item = items_[static_cast<std::size_t>(i)];
            if (item.separator || !item.enabled) continue;
            hover(name_of(static_cast<std::size_t>(i)), true);
            reveal(static_cast<std::size_t>(i));
            if (!fresh) access_->focus_changed(shown_.hovered);
            return;
        }
    }
    void reveal(std::size_t i) {
        auto& layer = scene_.layers[0];
        const auto& r = scene_.widgets[i].rect;
        if (r.top - 4 < layer.scroll) layer.scroll = r.top - 4;
        if (r.bottom + 4 > layer.scroll + layer.viewport.bottom) layer.scroll = r.bottom + 4 - layer.viewport.bottom;
        scene_.clamp_scroll(0);
        // 入场时实际客户区还小于最终视口。键盘或读屏移到被裁住的行时，
        // 先画出整行再报告焦点；首次显示前的初选不打断动效。
        if (!settled_ && IsWindowVisible(hwnd_)) {
            RECT visible{};
            const float dy = lift_ - layer.scroll;
            if (fade_ <= 0 || r.top + dy < 0 || !GetClientRect(hwnd_, &visible) ||
                r.bottom + dy > static_cast<float>(visible.bottom) / host_scale()) {
                layout_frame(1.);
                RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
            }
        }
    }
    void on_key(const MSG& msg) {
        if (msg.message == WM_SYSKEYDOWN) return close(0);
        if (msg.message != WM_KEYDOWN) return;
        switch (msg.wParam) {
            case VK_DOWN: return move(+1);
            case VK_UP: return move(-1);
            case VK_TAB: return close(0);
            case VK_HOME: return move(+1, false, true);
            case VK_END: return move(-1, false, true);
            case VK_RETURN: case VK_SPACE:
                // 启动菜单的按键尚未松开时，重复消息不应立即执行当前项。
                if (!(msg.lParam & (1L << 30))) choose(shown_.hovered);
                return;
            case VK_ESCAPE: case VK_F10: case VK_LEFT: case VK_APPS: return close(0);
            default: return;
        }
    }

    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<MenuFlyout*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->hwnd_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        return self ? self->handle(msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_PAINT: {
                PAINTSTRUCT ps;
                BeginPaint(hwnd_, &ps);
                if (canvas_.begin()) {
                    paint_content();
                    if (!canvas_.end()) InvalidateRect(hwnd_, nullptr, FALSE);
                }
                EndPaint(hwnd_, &ps);
                return 0;
            }
            case kFrame:
                if (!clock_.accept(wp)) return 0;
                if (!settled_) step(motion_clock());
                InvalidateRect(hwnd_, nullptr, FALSE);
                UpdateWindow(hwnd_);
                return 0;
            case kActivate: if (wp < items_.size()) choose(name_of(wp)); return 0;
            case WM_ERASEBKGND: {                                       // 窗口长大时新露出的一条先垫上底色；亚克力下纯黑就是透明
                if (settled_) return 1;                                 // 展开后保留背景，避免关闭前内容闪烁。
                RECT r{};
                GetClientRect(hwnd_, &r);
                SetDCBrushColor(reinterpret_cast<HDC>(wp), acrylic_ ? RGB(0, 0, 0) : to_colorref(palette_.role("panelMenu")));
                FillRect(reinterpret_cast<HDC>(wp), &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
                return 1;
            }
            case WM_SIZE: canvas_.resize(LOWORD(lp), HIWORD(lp)); return 0;
            case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
            case WM_MOUSEMOVE: {
                // 菜单弹出或长大时，系统会给没动过的指针补发移动消息，不能让它抢走键盘选中的那项
                POINT now{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ClientToScreen(hwnd_, &now);
                if (now.x == pointer_.x && now.y == pointer_.y) return 0;
                pointer_ = now;
                const auto* w = inside(lp) ? hit(lp) : nullptr;
                hover(w && w->enabled ? w->id : std::string{});
                return 0;
            }
            case WM_LBUTTONDOWN: case WM_RBUTTONDOWN: case WM_MBUTTONDOWN: {
                if (!inside(lp)) { close(0); return 0; }
                if (msg == WM_MBUTTONDOWN || release_) {
                    cancel_press();
                    InvalidateRect(hwnd_, nullptr, FALSE);
                    return 0;
                }
                const auto* w = hit(lp);
                shown_.pressed = w && w->enabled ? w->id : "";
                if (!shown_.pressed.empty()) release_ = msg == WM_LBUTTONDOWN ? WM_LBUTTONUP : WM_RBUTTONUP;
                hover(shown_.pressed);
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            case WM_LBUTTONUP: case WM_RBUTTONUP: {
                const auto* w = inside(lp) ? hit(lp) : nullptr;
                if (msg == release_ && w && w->enabled && w->id == shown_.pressed) choose(w->id);
                else if (release_) hover({});  // 松手前可能没收到最后一次移动，别让回车执行旧项。
                cancel_press();
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            case WM_MOUSEWHEEL: {
                const float previous = scene_.layers[0].scroll;
                scene_.layers[0].scroll -= static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA * 48;
                scene_.clamp_scroll(0);
                if (previous != scene_.layers[0].scroll) {
                    shown_.focused.clear();
                    shown_.hovered.clear();
                    cancel_press();
                }
                InvalidateRect(hwnd_, nullptr, FALSE);
                return 0;
            }
            case WM_TIMER:
                if (wp == kWatch) {                                     // 切到别的程序、主窗口没了，菜单跟着收
                    if (!owner_ready() || foreground_is_other_app()) close(0);
                }
                return 0;
            case WM_CAPTURECHANGED: if (reinterpret_cast<HWND>(lp) != hwnd_) close(0); return 0;
            case WM_DWMCOMPOSITIONCHANGED:
            case WM_CANCELMODE: case WM_DISPLAYCHANGE: case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_DPICHANGED: close(0); return 0;
            case WM_GETOBJECT: if (access_) return access_->on_get_object(wp, lp); break;
            case WM_CLOSE: close(0); return 0;
            case WM_NCDESTROY: SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0); hwnd_ = nullptr; done_ = true; return 0;
            default: break;
        }
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }

    HWND owner_, hwnd_ = nullptr;
    std::vector<Item> items_;
    std::optional<Anchor> anchor_;
    Canvas canvas_;
    Scene scene_;
    Interaction shown_;
    Palette palette_ = make_palette(false, false);
    std::unique_ptr<Accessibility> access_;
    WidgetMotion feel_;
    design::FrameClock clock_;
    RECT frame_{}, seed_{};
    float dpi_ = 96, width_ = 0, lift_ = 0, fade_ = 1;
    double opened_ = 0;
    POINT pointer_{};
    UINT release_ = 0;
    UINT result_ = 0;
    bool lead_ = false, pick_ = false, acrylic_ = false, from_below_ = false, moving_ = false, settled_ = false, done_ = false;
};

}  // namespace

void set_menu_style(const MenuStyle& style) { g_style = style; }
const MenuStyle& menu_style() { return g_style; }

#ifdef SZU_VIEW_TESTING
void set_menu_foreground_for_testing(DWORD process) {
    if (process) test_foreground_process = process;
    else test_foreground_process.reset();
}

// 只在假数据窗口测试中按需重绘现有场景，不从桌面取像素，也不模拟 DWM 阴影和材质。
bool save_popup_for_testing(HWND window, const Scene& scene, const Interaction& shown, const wchar_t* filename) {
    wchar_t folder[1024]{};
    const DWORD count = GetEnvironmentVariableW(L"SZU_FLYOUT_EVIDENCE", folder, 1024);
    if (!count) return true;
    RECT client{};
    if (count >= 1024 || !GetClientRect(window, &client) || client.right <= 0 || client.bottom <= 0 ||
        client.right > 4096 || client.bottom > 4096) return false;
    const UINT w = static_cast<UINT>(client.right), h = static_cast<UINT>(client.bottom);
    const float dpi = static_cast<float>(GetDpiForWindow(window));
    Microsoft::WRL::ComPtr<IWICImagingFactory> imaging;
    Microsoft::WRL::ComPtr<IWICBitmap> bitmap;
    Canvas canvas;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&imaging))) ||
        FAILED(imaging->CreateBitmap(w, h, GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnLoad, &bitmap)) ||
        !canvas.init() || !canvas.attach_bitmap(window, dpi, bitmap.Get())) return false;
    canvas.set_compact_type(true);
    canvas.set_text_scale(g_style.text_scale);
    if (!canvas.begin()) return false;
    const auto palette = make_palette(g_style.dark, g_style.high_contrast);
    const float width = static_cast<float>(w) * 96 / dpi, height = static_cast<float>(h) * 96 / dpi;
    if (scene.menu) paint_menu(canvas, palette, scene, shown, width, height);
    else paint(canvas, palette, scene, shown, width, height, 0);
    if (!canvas.end()) return false;
    const UINT bytes = w * h * 4;
    std::vector<BYTE> pixels(bytes);
    if (FAILED(bitmap->CopyPixels(nullptr, w * 4, bytes, pixels.data()))) return false;
    BITMAPFILEHEADER header{};
    BITMAPINFOHEADER info{};
    header.bfType = 0x4d42;
    header.bfOffBits = sizeof header + sizeof info;
    header.bfSize = header.bfOffBits + bytes;
    info.biSize = sizeof info;
    info.biWidth = client.right;
    info.biHeight = -client.bottom;
    info.biPlanes = 1;
    info.biBitCount = 32;
    std::FILE* out = nullptr;
    if (_wfopen_s(&out, (std::wstring(folder) + L"\\" + filename).c_str(), L"wbx") || !out) return false;
    const bool ok = std::fwrite(&header, sizeof header, 1, out) == 1 && std::fwrite(&info, sizeof info, 1, out) == 1 &&
                    std::fwrite(pixels.data(), bytes, 1, out) == 1;
    return std::fclose(out) == 0 && ok;
}

bool save_menu_for_testing(HWND window, const wchar_t* filename) {
    const auto* menu = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return menu && save_popup_for_testing(window, menu->host_scene(), menu->interaction_for_testing(), filename);
}

bool menu_bounds_for_testing(HWND window, POINT point) {
    auto* menu = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return menu && menu->bounds_for_testing(point);
}

IRawElementProviderFragment* menu_node_for_testing(HWND window, std::size_t index) {
    auto* menu = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return menu ? menu->node_for_testing(index) : nullptr;
}

float seek_menu_for_testing(HWND window, double t, bool acrylic) {
    auto* menu = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    return menu ? menu->seek_for_testing(t, acrylic) : -1.f;
}

void paint_menu_for_testing(HWND window, Canvas& canvas) {
    const auto* menu = reinterpret_cast<MenuFlyout*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!menu) return;
    const auto& scene = menu->host_scene();
    const auto& view = scene.layers[0].viewport;
    paint_menu(canvas, make_palette(g_style.dark, g_style.high_contrast), scene,
               menu->interaction_for_testing(), view.right, view.bottom);
}
#endif

void set_menu_glyph(HMENU menu, UINT command, const char* name) {
    MENUITEMINFOW info{};
    info.cbSize = sizeof info;
    info.fMask = MIIM_DATA;
    info.dwItemData = reinterpret_cast<ULONG_PTR>(name);
    SetMenuItemInfoW(menu, command, FALSE, &info);
}

MenuAnchor::MenuAnchor(HWND window, RECT screen, bool combo, bool keyboard, bool leading) {
    g_anchor = Anchor{window, screen, combo, keyboard, leading};
}
MenuAnchor::~MenuAnchor() { g_anchor.reset(); }

UINT popup_menu(HWND owner, HMENU menu, UINT flags, POINT at) {
    if (g_anchor && g_anchor->window == owner && g_anchor->leading) {
        flags &= ~(TPM_RIGHTALIGN | TPM_CENTERALIGN);
        at.x = g_anchor->rect.left;
    }
    const auto system = [&] { return static_cast<UINT>(TrackPopupMenuEx(menu, flags | TPM_RETURNCMD | TPM_NONOTIFY, at.x, at.y, owner, nullptr)); };
    std::vector<Item> items;
    if (g_open || g_style.high_contrast || !IsWindow(owner) || !read(menu, items)) return system();
    struct Guard { Guard() { g_open = true; } ~Guard() { g_open = false; } } guard;
    // 锚点只给从这个窗口的控件打开的菜单用；托盘菜单、右键菜单按坐标走
    auto anchor = std::exchange(g_anchor, std::nullopt);
    if (anchor && anchor->window != owner) anchor.reset();
    MenuFlyout flyout(owner, std::move(items), anchor);
    if (const auto choice = flyout.run(flags, at)) return *choice;
    return system();
}

}  // namespace szu::app
