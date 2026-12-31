// 自绘菜单的真窗口测试：键盘、鼠标、禁用项、点外面、贴着控件摆放。不碰网络，也不读写任何设置。
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <cstdio>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "menu_flyout.hpp"
#include "native_pixel_fixture.hpp"

namespace szu::app {
void set_menu_foreground_for_testing(DWORD process);
bool save_menu_for_testing(HWND window, const wchar_t* filename);
float seek_menu_for_testing(HWND window, double t, bool acrylic);
bool menu_bounds_for_testing(HWND window, POINT point);
IRawElementProviderFragment* menu_node_for_testing(HWND window, std::size_t index);
void paint_menu_for_testing(HWND window, Canvas& canvas);
}
using namespace szu::app;

namespace {
using Microsoft::WRL::ComPtr;
int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s\n", what);
}

HWND menu_window() {
    HWND found = nullptr;
    while ((found = FindWindowExW(nullptr, found, L"SZUConnect.Menu.v1", nullptr)) != nullptr)
        if (GetWindowThreadProcessId(found, nullptr) == GetCurrentThreadId()) return found;
    return nullptr;
}
ComPtr<IRawElementProviderSimple> menu_provider(std::size_t index) {
    ComPtr<IRawElementProviderFragment> node;
    node.Attach(menu_node_for_testing(menu_window(), index));
    ComPtr<IRawElementProviderSimple> simple;
    if (node) node.As(&simple);
    return simple;
}
bool selection_matches(std::size_t index, bool expected) {
    const auto node = menu_provider(index);
    ComPtr<IUnknown> pattern;
    ComPtr<ISelectionItemProvider> item;
    BOOL selected = FALSE;
    VARIANT state{};
    return node && SUCCEEDED(node->GetPatternProvider(UIA_SelectionItemPatternId, pattern.GetAddressOf())) && pattern &&
        SUCCEEDED(pattern.As(&item)) && SUCCEEDED(item->get_IsSelected(&selected)) && (selected != FALSE) == expected &&
        SUCCEEDED(node->GetPropertyValue(UIA_SelectionItemIsSelectedPropertyId, &state)) &&
        state.vt == VT_BOOL && (state.boolVal == VARIANT_TRUE) == expected;
}
std::vector<std::function<void()>> script;
std::size_t script_at = 0;
void CALLBACK play(HWND window, UINT, UINT_PTR id, DWORD) {
    if (script_at >= script.size()) {
        KillTimer(window, id);
        if (const HWND open = menu_window()) PostMessageW(open, WM_CLOSE, 0, 0);
        return;
    }
    script[script_at++]();
}
UINT run(HWND owner, HMENU menu, UINT flags, POINT at, std::vector<std::function<void()>> steps) {
    script = std::move(steps);
    script_at = 0;
    SetTimer(owner, 1, 420, play);                                       // 比展开动画长，每一步都落在稳定画面上
    const UINT result = popup_menu(owner, menu, flags, at);
    KillTimer(owner, 1);
    check(!menu_window(), "the flyout is gone when the call returns");
    return result;
}
// 展开过程里菜单窗口每动一次就记一次位置
std::vector<RECT> seen;
LRESULT CALLBACK watch(int code, WPARAM wparam, LPARAM lparam) {
    const auto* sent = reinterpret_cast<const CWPSTRUCT*>(lparam);
    if (code == HC_ACTION && sent->message == WM_WINDOWPOSCHANGED) {
        wchar_t name[64]{};
        GetClassNameW(sent->hwnd, name, 64);
        const auto& at = *reinterpret_cast<const WINDOWPOS*>(sent->lParam);
        if (std::wstring_view(name) == L"SZUConnect.Menu.v1" && !(at.flags & SWP_NOSIZE) && at.cx > 40)
            seen.push_back({at.x, at.y, at.x + at.cx, at.y + at.cy});
    }
    return CallNextHookEx(nullptr, code, wparam, lparam);
}
bool grows(HWND owner, HMENU menu, POINT at, bool upwards) {
    seen.clear();
    const HHOOK hook = SetWindowsHookExW(WH_CALLWNDPROC, watch, nullptr, GetCurrentThreadId());
    run(owner, menu, 0, at, {[] { PostMessageW(menu_window(), WM_KEYDOWN, VK_ESCAPE, 0); }});
    if (hook) UnhookWindowsHookEx(hook);
    if (seen.size() < 2) return false;
    const RECT last = seen.back();
    bool pinned = true, forward = true;
    for (std::size_t i = 0; i < seen.size(); ++i) {
        pinned &= upwards ? seen[i].bottom == last.bottom : seen[i].top == last.top;
        if (i) forward &= upwards ? seen[i].top <= seen[i - 1].top : seen[i].bottom >= seen[i - 1].bottom;
    }
    return pinned && forward;
}
void key(WPARAM code) { PostMessageW(menu_window(), WM_KEYDOWN, code, 0); }
int pixels(HWND window, int dip) { return MulDiv(dip, static_cast<int>(GetDpiForWindow(window)), 96); }
void mouse_at(UINT message, int x, int y) { PostMessageW(menu_window(), message, message == WM_LBUTTONDOWN ? MK_LBUTTON : 0, MAKELPARAM(x, y)); }
void mouse(UINT message, int x, int y) {
    const HWND window = menu_window();
    mouse_at(message, pixels(window, x), pixels(window, y));
}

HMENU sample() {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING | MF_DISABLED, 0, L"教学 / 办公区，上次确认 12-27 10:20");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 11, L"检测\tCtrl+R");
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 12, L"登录校园网\tCtrl+L");
    AppendMenuW(menu, MF_STRING | MF_CHECKED, 13, L"历史记录\tCtrl+Y");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 14, L"退出");
    set_menu_glyph(menu, 11, "f.redo");
    set_menu_glyph(menu, 12, "f.key");
    set_menu_glyph(menu, 13, "f.hist");
    set_menu_glyph(menu, 14, "f.exit");
    return menu;
}
}  // namespace

int wmain(int argc, wchar_t**) {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 3;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SZUConnect.MenuTestOwner";
    RegisterClassW(&wc);
    const HWND owner = CreateWindowExW(0, wc.lpszClassName, L"menu owner", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 200, 160, 600, 500, nullptr, nullptr, wc.hInstance, nullptr);
    if (!owner) return 3;
    // Test key sequences independently of which application the user is working in.
    set_menu_foreground_for_testing(GetCurrentProcessId());
    MONITORINFO monitor{};
    monitor.cbSize = sizeof monitor;
    if (!GetMonitorInfoW(MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST), &monitor)) return 3;
    const RECT work = monitor.rcWork;
    const auto px = [owner](int dip) { return pixels(owner, dip); };
    std::printf("Owner DPI %u, work area %ld x %ld\n", GetDpiForWindow(owner), work.right - work.left, work.bottom - work.top);
    HMENU menu = sample();
    const POINT at{work.left + px(40), work.top + px(60)};

    bool moved_away = false;
    bool late_input = false;
    check(run(owner, menu, 0, at, {[&] {
        moved_away = menu_window() != nullptr;
        set_menu_foreground_for_testing(GetCurrentProcessId() + 1);
    }, [&] {
        late_input = true;
        key(VK_DOWN);
        key(VK_RETURN);
    }}) == 0 && moved_away && !late_input, "switching to another process cancels before the next command");
    set_menu_foreground_for_testing(GetCurrentProcessId());

    for (const bool motion : {true, false}) {
        set_menu_style({false, false, false, motion, 1});
        check(run(owner, menu, 0, at, {[] { key(VK_DOWN); }, [motion] {
            if (motion) check(save_menu_for_testing(menu_window(), L"menu-focus.bmp"), "render menu with keyboard focus");
            key(VK_RETURN);
        }}) == 11, "down then enter picks the first usable item, past the caption");
        check(run(owner, menu, 0, at, {[] { key(VK_DOWN); }, [] { key(VK_DOWN); }, [] { key(VK_RETURN); }}) == 13, "a disabled item is skipped");
        check(run(owner, menu, 0, at, {[] { key(VK_UP); }, [] { key(VK_SPACE); }}) == 14, "up starts from the last item");
        check(run(owner, menu, 0, at, {[] { key(VK_ESCAPE); }}) == 0, "escape cancels");
        check(run(owner, menu, 0, at, {[] { key(VK_RETURN); }, [] { key(VK_ESCAPE); }}) == 0, "enter without a selection does nothing");
    }
    set_menu_style({true, false, false, true, 1});
    RECT frame{};
    check(run(owner, menu, 0, at, {[&] { GetWindowRect(menu_window(), &frame); }, [] { mouse(WM_MOUSEMOVE, 60, 48); }, [] { mouse(WM_LBUTTONDOWN, 60, 48); }, [] { mouse(WM_LBUTTONUP, 60, 48); }}) == 11, "a click picks the item under the pointer");
    check(frame.left == at.x && frame.top == at.y, "without an anchor the menu opens at the given point");
    check(run(owner, menu, 0, at, {[] {
        mouse(WM_LBUTTONDOWN, 60, 48);
        mouse(WM_RBUTTONUP, 60, 48);
        mouse(WM_MBUTTONDOWN, 60, 48);
        mouse(WM_MBUTTONUP, 60, 48);
        mouse(WM_LBUTTONUP, 60, 48);
        key(VK_ESCAPE);
    }}) == 0, "a different mouse button cannot finish an old press");
    check(run(owner, menu, 0, at, {[] {
        mouse(WM_LBUTTONDOWN, 60, 48);
        key(VK_DOWN);
        mouse(WM_LBUTTONUP, 60, 48);
        key(VK_RETURN);
    }}) == 13, "keyboard movement disarms a pending mouse press and keeps the new choice");
    check(run(owner, menu, 0, at, {[] {
        mouse(WM_LBUTTONDOWN, 60, 48);
        mouse(WM_LBUTTONUP, -40, -40);
        key(VK_RETURN);
        key(VK_ESCAPE);
    }}) == 0, "release outside without a last mouse move leaves no stale command for Enter");
    check(run(owner, menu, 0, at, {[] { mouse(WM_LBUTTONDOWN, 60, 86); }, [] { mouse(WM_LBUTTONUP, 60, 86); }, [] { key(VK_ESCAPE); }}) == 0, "a disabled item ignores clicks");
    check(run(owner, menu, 0, at, {[] { mouse(WM_LBUTTONDOWN, 60, 48); }, [] { mouse(WM_LBUTTONUP, 60, 160); }, [] { key(VK_ESCAPE); }}) == 0, "press and release on different items cancels the pick");
    check(run(owner, menu, 0, at, {[] { mouse(WM_LBUTTONDOWN, -40, -40); }}) == 0, "pressing outside closes it");
    const LONG x = work.right - px(72);
    const RECT more{x, work.top + px(60), x + px(32), work.top + px(92)};
    {
        const MenuAnchor anchor(owner, more, false, false);
        HMENU filters = CreatePopupMenu();
        AppendMenuW(filters, MF_STRING, 1, L"连接事件");
        AppendMenuW(filters, MF_STRING | MF_CHECKED, 2, L"全部检测");
        AppendMenuW(filters, MF_STRING, 3, L"操作记录");
        AppendMenuW(filters, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(filters, MF_STRING | MF_CHECKED, 5, L"仅看失败");
        check(run(owner, filters, 0, {}, {[] {
            const auto checked = menu_provider(4), plain = menu_provider(0);
            ComPtr<IUnknown> pattern, unsupported;
            ComPtr<IToggleProvider> toggle;
            ToggleState state = ToggleState_Off;
            VARIANT value{};
            check(checked && SUCCEEDED(checked->GetPatternProvider(UIA_TogglePatternId, pattern.GetAddressOf())) && pattern &&
                  SUCCEEDED(pattern.As(&toggle)) && SUCCEEDED(toggle->get_ToggleState(&state)) && state == ToggleState_On &&
                  SUCCEEDED(checked->GetPropertyValue(UIA_ToggleToggleStatePropertyId, &value)) &&
                  value.vt == VT_I4 && value.lVal == ToggleState_On, "the check mark is readable without changing the choice");
            check(plain && SUCCEEDED(plain->GetPatternProvider(UIA_TogglePatternId, unsupported.GetAddressOf())) && !unsupported,
                  "an ordinary command is not announced as a switch");
            key(VK_DOWN);
            key(VK_RETURN);
        }}) == 3, "an anchored filter starts at its current choice, before the independent check mark");
        DestroyMenu(filters);
    }
    {
        const MenuAnchor anchor(owner, more, false, false);
        run(owner, menu, 0, {0, 0}, {[&] { GetWindowRect(menu_window(), &frame); }, [] { key(VK_ESCAPE); }});
        check(frame.right == more.right && frame.top == more.bottom + px(4), "an icon button opens a right-aligned menu just below it");
    }
    {
        run(owner, menu, 0, at, {[&] { GetWindowRect(menu_window(), &frame); }, [] { key(VK_ESCAPE); }});
        check(frame.left == at.x && frame.top == at.y, "a used anchor never leaks into the next menu");
    }
    HMENU modes = CreatePopupMenu();
    AppendMenuW(modes, MF_STRING, 1, L"快速，一项通过即可");
    AppendMenuW(modes, MF_STRING | MF_CHECKED, 2, L"完整，等待所有结果");
    const LONG center = (work.top + work.bottom) / 2;
    const RECT box{x - px(120), center - px(16), x, center + px(16)};
    {
        const MenuAnchor anchor(owner, box, true, true);
        check(run(owner, modes, 0, {}, {[] {
            check(selection_matches(0, false) && selection_matches(1, true), "the combo exposes both UIA selection states");
            PostMessageW(menu_window(), WM_KEYDOWN, VK_RETURN, 1L << 30);
            PostMessageW(menu_window(), WM_KEYDOWN, VK_SPACE, 1L << 30);
            key(VK_ESCAPE);
        }}) == 0, "holding down the opening key cannot submit the selected option");
    }
    {
        const MenuAnchor anchor(owner, box, true, true);
        const HWND before = GetFocus();
        bool stayed_open = false;
        check(run(owner, modes, 0, {}, {[] { key(VK_TAB); }, [&] {
            stayed_open = true;
            key(VK_ESCAPE);
        }}) == 0 && !stayed_open && GetFocus() == before, "tab returns to the invoking control without choosing an item");
    }
    {
        const MenuAnchor anchor(owner, box, true, true);
        check(run(owner, modes, 0, {0, 0}, {[&] {
            GetWindowRect(menu_window(), &frame);
            check(save_menu_for_testing(menu_window(), L"combo-dark.bmp"), "render checked combo");
            nativepixels::Surface image;
            const HWND window = menu_window();
            const bool ready = image.init(window, static_cast<float>(GetDpiForWindow(window))) && image.canvas.begin();
            check(ready, "create isolated focus sample");
            if (ready) {
                image.canvas.set_compact_type(true);
                paint_menu_for_testing(window, image.canvas);
                check(image.canvas.end(), "paint checked keyboard combo");
                const int cx = (frame.right - frame.left) / 2, h = frame.bottom - frame.top;
                const COLORREF edge = image.pixel(cx, h - px(5));
                const COLORREF gap = image.pixel(cx, h - px(2));
                const COLORREF bar = image.pixel(px(5), h - px(20));
                check(edge != CLR_INVALID && GetRValue(edge) > 200 && gap != CLR_INVALID && GetRValue(gap) < 100,
                      "keyboard ring sits within the row and leaves the bottom margin dark");
                check(bar != CLR_INVALID && GetBValue(bar) > GetRValue(bar) + 50,
                      "selection indicator remains visible over the inset focus ring");
            }
        }, [] { key(VK_UP); }, [] { key(VK_RETURN); }}) == 1, "opened by keyboard, the selection starts on the current value");
        check((frame.left == box.left - px(4) || frame.right == box.right + px(4)) && frame.top < box.top && frame.bottom > box.bottom, "a drop-down covers its box with the current value");
    }
    for (const auto& [code, expected] : {std::pair<WPARAM, UINT>{VK_UP, 1}, {VK_DOWN, 1}}) {
        const MenuAnchor anchor(owner, box, true, false);
        check(run(owner, modes, 0, {0, 0}, {[code] { key(code); }, [] { key(VK_RETURN); }}) == expected,
              "opened by mouse, arrows still move from the current value and wrap around");
    }
    HMENU sites = CreatePopupMenu();
    AppendMenuW(sites, MF_STRING, 1, L"百度");
    AppendMenuW(sites, MF_STRING, 2, L"腾讯网");
    {
        const RECT left_more{work.left + px(224), more.top, work.left + px(256), more.bottom};
        const MenuAnchor anchor(owner, left_more, false, false);
        run(owner, sites, TPM_RIGHTALIGN, {}, {[&] { GetWindowRect(menu_window(), &frame); key(VK_ESCAPE); }});
        check(frame.right == left_more.right && frame.top == left_more.bottom + px(4),
              "the panel ellipsis keeps its trailing edge on the left side of the monitor");
    }
    {
        const LONG left = (work.left + work.right) / 2;
        const RECT detached{left, more.top, left + px(32), more.bottom};
        const MenuAnchor anchor(owner, detached, false, false, true);
        run(owner, sites, TPM_RIGHTALIGN, {}, {[&] { GetWindowRect(menu_window(), &frame); key(VK_ESCAPE); }});
        check(frame.left == detached.left && frame.top == detached.bottom + px(4),
              "the detached caption menu opens inward from the leading button");
    }
    run(owner, sites, 0, at, {[&] { GetWindowRect(menu_window(), &frame); }, [] { key(VK_ESCAPE); }});
    check(frame.right - frame.left >= px(216), "plain menus retain the same minimum width without a leading icon");
    {
        const MenuAnchor anchor(owner, box, true, false);
        check(run(owner, sites, 0, {0, 0}, {[&] { GetWindowRect(menu_window(), &frame); }, [] { key(VK_DOWN); }, [] { key(VK_RETURN); }}) == 1,
              "a list without a current value starts at its first item");
        check(frame.top >= box.bottom && frame.right == box.right, "and opens below its box instead of covering it");
    }
    DestroyMenu(sites);
    // 省略号在屏幕下方时，菜单从按钮那一侧往上长：底边钉住，只有上边在动；反过来往下长时上边钉住
    const RECT low{x, work.bottom - px(92), x + px(32), work.bottom - px(60)}, high = more;
    for (const bool upwards : {true, false}) {
        const MenuAnchor anchor(owner, upwards ? low : high, false, false);
        check(grows(owner, menu, {0, 0}, upwards), upwards ? "above its button the menu grows upwards" : "below its button the menu grows downwards");
        check(!seen.empty() && (upwards ? seen.back().bottom <= low.top : seen.back().top >= high.bottom), "and stays on that side of the button");
    }
    {
        const MenuAnchor anchor(owner, low, false, false);
        run(owner, menu, 0, {0, 0}, {[&] { GetWindowRect(menu_window(), &frame); }, [] { key(VK_ESCAPE); }});
        check(frame.bottom == low.top - px(4) && frame.top >= work.top + px(8), "near the bottom edge it opens upwards and stays on screen");
    }
    // 九个菜单项、三处分隔，保留图标、间距、快捷键和禁用状态。
    HMENU panel = CreatePopupMenu();
    const auto add = [panel](UINT id, const wchar_t* title, const char* icon) {
        AppendMenuW(panel, MF_STRING | (id == 2 ? MF_GRAYED : 0), id, title);
        set_menu_glyph(panel, id, icon);
    };
    add(1, L"检测\tCtrl+R", "f.redo");
    add(2, L"登录校园网\tCtrl+L", "f.key");
    AppendMenuW(panel, MF_SEPARATOR, 0, nullptr);
    add(3, L"历史记录\tCtrl+Y", "f.hist");
    add(4, L"网络详情\tCtrl+I", "f.line");
    AppendMenuW(panel, MF_SEPARATOR, 0, nullptr);
    add(5, L"设置…\tCtrl+,", "f.gear");
    add(6, L"帮助", "f.help");
    add(7, L"检查更新…", "f.dl");
    add(8, L"关于深大随连", "f.info");
    AppendMenuW(panel, MF_SEPARATOR, 0, nullptr);
    add(9, L"退出", "f.exit");
    for (const bool dark : {false, true}) {
        set_menu_style({dark, false, false, true, 1});
        const MenuAnchor anchor(owner, low, false, false);
        check(run(owner, panel, 0, {}, {[&] {
            GetWindowRect(menu_window(), &frame);
            int material = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(menu_window(), 38, &material, sizeof material)))
                check(material == 1, "opaque flyout explicitly disables the system backdrop");
            check(save_menu_for_testing(menu_window(), dark ? L"panel-dark.bmp" : L"panel-light.bmp"), "render panel menu");
            mouse(WM_LBUTTONDOWN, 60, 20);
            mouse(WM_LBUTTONUP, 60, 20);
        }}) == 1, "the first action in the upward panel is clickable");
        check(frame.right == low.right && frame.bottom == low.top - px(4), "panel menu stays attached to its right edge");
    }
    {
        // 固定在首段帧，不靠定时器恰好赶上动画。用当前可见客户区的位置点最后一行。
        set_menu_style({false, false, false, false, 1});
        const MenuAnchor anchor(owner, low, false, false);
        check(run(owner, panel, 0, {}, {[&] {
            const HWND window = menu_window();
            const float full = seek_menu_for_testing(window, 1., true);
            const float solid = seek_menu_for_testing(window, 0., false);
            const float first = seek_menu_for_testing(window, 0., true);
            const float early = seek_menu_for_testing(window, .08, true);
            check(first == 0 && first < early && early < full && full > .70f && full < .72f && solid == 1,
                  "menu tint follows the opening fade only on glass");
            RECT opening{};
            GetWindowRect(window, &opening);
            check(opening.bottom == frame.bottom && opening.top > frame.top, "early frame is still growing upward");
            check(save_menu_for_testing(window, L"panel-opening.bmp"), "render the partial menu before its first click");
            check(menu_bounds_for_testing(window, {px(60), opening.bottom - opening.top - px(20)}),
                  "the accessible menu item follows the visible row throughout the upward reveal");
            const auto point = MAKELPARAM(px(60), opening.bottom - opening.top - px(20));
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
            SendMessageW(window, WM_LBUTTONUP, 0, point);
        }}) == 9, "a first click during the upward reveal selects the visible row");
    }
    {
        set_menu_style({false, false, false, false, 1.5f});
        const MenuAnchor anchor(owner, low, false, false);
        RECT full{};
        check(run(owner, panel, 0, {}, {[&] {
            const HWND window = menu_window();
            GetWindowRect(window, &full);
            seek_menu_for_testing(window, .08, false);
            RECT partial{};
            GetWindowRect(window, &partial);
            check(partial.top > full.top, "the enlarged first row starts outside the upward reveal");
            key(VK_HOME);
        }, [&] {
            const HWND window = menu_window();
            RECT current{};
            GetWindowRect(window, &current);
            check(EqualRect(&current, &full) && menu_bounds_for_testing(window, {px(60), px(20)}),
                  "Home immediately reveals the first row and its accessible bounds");
            seek_menu_for_testing(window, .08, false);
            ComPtr<IRawElementProviderFragment> first;
            first.Attach(menu_node_for_testing(window, 0));
            check(first && SUCCEEDED(first->SetFocus()) && GetWindowRect(window, &current) &&
                  EqualRect(&current, &full) && menu_bounds_for_testing(window, {px(60), px(20)}),
                  "reader focus also reveals a row clipped by the opening animation");
            key(VK_RETURN);
        }}) == 1, "Enter invokes the revealed large-text item");
    }
    DestroyMenu(panel);
    {
        // 桌面合成切换期间不沿用旧的透明画布。这里只给测试窗口发消息。
        set_menu_style({true, false, true, false, 1});
        const MenuAnchor anchor(owner, low, false, true);
        bool notified = false, stayed_open = false;
        check(run(owner, menu, 0, {}, {[&] {
            const HWND window = menu_window();
            notified = window && PostMessageW(window, WM_DWMCOMPOSITIONCHANGED, 0, 0);
        }, [&] {
            stayed_open = true;
            key(VK_ESCAPE);
        }}) == 0, "composition changes never invoke the keyboard selection");
        check(notified && !stayed_open, "a composition change dismisses the open menu");
        set_menu_style({true, false, false, true, 1});
    }
    HMENU long_list = CreatePopupMenu();
    for (UINT i = 1; i <= 160; ++i)
        AppendMenuW(long_list, MF_STRING | (i == 110 ? MF_CHECKED : 0), i, L"模拟选项");
    const LONG y = work.top + (work.bottom - work.top) * 2 / 3;
    const RECT middle{x - px(100), y, x + px(32), y + px(32)};
    {
        const MenuAnchor anchor(owner, middle, false, true);
        const HWND before = GetFocus();
        check(run(owner, long_list, 0, {}, {[&] { GetWindowRect(menu_window(), &frame); key(VK_ESCAPE); }}) == 0, "escape dismisses a tall keyboard menu");
        check(frame.bottom == middle.top - px(4) && frame.top >= work.top + px(8), "a tall flyout uses the larger side without covering its button");
        check(GetFocus() == before, "cancel preserves owner focus");
    }
    for (const auto& [code, expected] : {std::pair<WPARAM, UINT>{VK_HOME, 1}, {VK_END, 160}}) {
        const MenuAnchor anchor(owner, middle, true, true);
        check(run(owner, long_list, 0, {}, {[code] { key(code); key(VK_RETURN); }}) == expected, "home and end navigate to the boundaries even with a checked item");
    }
    {
        const MenuAnchor anchor(owner, middle, true, false);
        check(run(owner, long_list, 0, {}, {[&] {
            GetWindowRect(menu_window(), &frame);
            const int cy = y + px(16) - frame.top;
            mouse_at(WM_LBUTTONDOWN, px(60), cy);
            mouse_at(WM_LBUTTONUP, px(60), cy);
        }}) == 110, "a checked row deep in a scrollable list opens directly over its anchor");
    }
    {
        set_menu_style({false, false, false, false, 1});
        const MenuAnchor anchor(owner, middle, true, false);
        check(run(owner, long_list, 0, {}, {[&] {
            const HWND window = menu_window();
            seek_menu_for_testing(window, .08, true);
            GetWindowRect(window, &frame);
            const auto point = MAKELPARAM(px(60), y + px(16) - frame.top);
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
            SendMessageW(window, WM_LBUTTONUP, 0, point);
        }}) == 110, "the checked row of an expanding long combo remains clickable at the anchor");
    }
    {
        const MenuAnchor anchor(owner, middle, true, false);
        check(run(owner, long_list, 0, {}, {[&] {
            GetWindowRect(menu_window(), &frame);
            const int cy = y + px(8) - frame.top;
            PostMessageW(owner, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), 0);
            mouse_at(WM_LBUTTONDOWN, px(60), cy);
            mouse_at(WM_LBUTTONUP, px(60), cy);
        }}) == 111, "the non-activating combo consumes wheel input addressed to its focused owner");
        set_menu_style({true, false, false, true, 1});
    }
    DestroyMenu(long_list);
    {
        const MenuAnchor anchor(owner, more, false, true);
        bool disabled = false;
        check(run(owner, menu, 0, {}, {[&] {
            EnableWindow(owner, FALSE);
            disabled = !IsWindowEnabled(owner);
            if (const HWND window = menu_window()) PostMessageW(window, WM_KEYDOWN, VK_RETURN, 0);
        }}) == 0 && disabled, "an owner blocked by a modal dialog cannot submit its old menu choice");
        EnableWindow(owner, TRUE);
    }
    set_menu_foreground_for_testing(0);
    if (argc > 1) Sleep(0);
    DestroyMenu(menu);
    DestroyMenu(modes);
    DestroyWindow(owner);
    CoUninitialize();
    std::printf("Menu flyout: %d failures.\n", failures);
    return failures ? 1 : 0;
}
