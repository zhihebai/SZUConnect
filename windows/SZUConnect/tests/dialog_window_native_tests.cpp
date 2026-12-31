// 确认小窗的真窗口测试：默认焦点在取消、键盘和鼠标、主窗口锁定与还原。不碰网络和设置。
#include <windows.h>
#include <objbase.h>
#include <UIAutomation.h>
#include <wrl/client.h>

#include <cstdio>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "dialog_window.hpp"
#include "menu_flyout.hpp"

namespace szu::app {
IRawElementProviderFragment* dialog_action_for_testing(HWND window);
}
using namespace szu::app;

namespace {
int failures = 0;
unsigned animated_exits = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s\n", what);
}
HWND dialog() {
    HWND found = nullptr;
    while ((found = FindWindowExW(nullptr, found, L"SZUConnect.Dialog.v1", nullptr)) != nullptr)
        if (GetWindowThreadProcessId(found, nullptr) == GetCurrentThreadId()) return found;
    return nullptr;
}
std::vector<std::function<void()>> script;
std::size_t script_at = 0;
void CALLBACK play(HWND window, UINT, UINT_PTR id, DWORD) {
    if (script_at >= script.size()) {
        KillTimer(window, id);
        if (const HWND open = dialog()) PostMessageW(open, WM_CLOSE, 0, 0);
        return;
    }
    script[script_at++]();
}
void verify_exit(HWND owner, HWND prompt) {
    const auto first = dialog_paint_for_testing(prompt);
    check(first.exiting && first.clock_running && !IsWindowEnabled(prompt) && IsWindowEnabled(owner) &&
          GetFocus() != prompt && GetCapture() != prompt && SendMessageW(prompt, WM_NCHITTEST, 0, 0) == HTTRANSPARENT,
          "the modal call returns with an inert, click-through paint surface and an enabled owner");
    const HWND focus = GetFocus();
    SendMessageW(prompt, WM_KEYDOWN, VK_TAB, 0);
    SendMessageW(prompt, WM_KEYDOWN, VK_RETURN, 0);
    SendMessageW(prompt, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(60, 60));
    check(GetFocus() == focus && GetCapture() != prompt, "retiring input cannot capture the pointer or change focus");
    const auto deadline = GetTickCount64() + 1100;
    while (IsWindow(prompt) && GetTickCount64() < deadline) {
        MSG msg{};
        if (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { PostQuitMessage(static_cast<int>(msg.wParam)); break; }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        } else MsgWaitForMultipleObjectsEx(0, nullptr, 40, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    }
    const auto end = dialog_paint_for_testing(nullptr);
    check(!IsWindow(prompt) && end.exiting && end.monotonic && end.exit_frames && !end.clock_running &&
          end.opacity == 0 && end.zoom == 1.05f && end.background == (end.composed ? 0.f : 1.f),
          "the native exit mirrors scale and opacity through the last paint and stops its clock");
    if (IsWindow(prompt)) SendMessageW(prompt, WM_CLOSE, 0, 0);
    ++animated_exits;
}
bool run(HWND owner, HWND timer, const DialogText& text, std::vector<std::function<void()>> steps,
         bool drain = true, UINT interval = 420) {
    script = std::move(steps);
    script_at = 0;
    SetTimer(timer, 1, interval, play);
    const bool result = confirm_dialog(owner, text);
    KillTimer(timer, 1);
    if (const HWND old = dialog(); old && drain) verify_exit(owner, old);
    if (drain) check(!dialog(), "no retiring window remains after the last frame");
    return result;
}
void key(WPARAM code) { PostMessageW(dialog(), WM_KEYDOWN, code, 0); }
void press(int x, int y) {
    PostMessageW(dialog(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(x, y));
    PostMessageW(dialog(), WM_LBUTTONUP, 0, MAKELPARAM(x, y));
}
void check_entry(bool motion, bool transparency) {
    const auto entry = dialog_paint_for_testing(dialog());
    check(entry.frames > 0 && entry.monotonic && entry.opacity == 1 && entry.zoom == 1,
          "the dialog finishes its reveal at full opacity and native scale");
    check(!entry.composed || transparency, "no translucent surface when disabled");
    if (motion && !entry.limited) {
        check(entry.frames >= 2 && entry.first_opacity == 0 && entry.first_zoom == 1.05f,
              "the first frame starts transparent and five percent larger");
        check(entry.first_background == (entry.composed ? 0.f : 1.f),
              "the composed background follows content opacity; the solid fallback stays opaque");
    } else {
        check(entry.first_opacity == 1 && entry.first_zoom == 1 && entry.first_background == 1 && !entry.composed,
              "the static path paints the final solid frame immediately");
    }
}
// 只让窗口擦除一块测试位图，不读取屏幕，也不修改系统配色。
bool erases_with_window_color() {
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return false;
    const HBITMAP image = CreateBitmap(1, 1, 1, 32, nullptr);
    const HGDIOBJ previous = image ? SelectObject(dc, image) : nullptr;
    const COLORREF background = GetSysColor(COLOR_WINDOW);
    const bool ok = previous && SetPixelV(dc, 0, 0, background ^ 0x00ffffffU) &&
                    SendMessageW(dialog(), WM_ERASEBKGND, reinterpret_cast<WPARAM>(dc), 0) &&
                    GetPixel(dc, 0, 0) == background;
    if (previous) SelectObject(dc, previous);
    if (image) DeleteObject(image);
    DeleteDC(dc);
    return ok;
}
}  // namespace

int wmain() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 3;
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SZUConnect.DialogTestOwner";
    RegisterClassW(&wc);
    const HWND owner = CreateWindowExW(0, wc.lpszClassName, L"dialog owner", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 300, 160, 600, 500, nullptr, nullptr, wc.hInstance, nullptr);
    const HWND timer = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    if (!owner || !timer) return 3;
    SetForegroundWindow(owner);
    const auto px = [owner](int dip) { return MulDiv(dip, static_cast<int>(GetDpiForWindow(owner)), 96); };
    std::printf("Owner DPI %u\n", GetDpiForWindow(owner));
    const DialogText quit{L"退出深大随连？", L"未保存的修改会丢失。", L"退出"};
    for (const bool motion : {true, false}) {
        set_menu_style({false, false, motion, motion, 1});
        bool locked = false, animate = false;
        const auto previous = animated_exits;
        check(!run(owner, timer, quit, {[&] { locked = !IsWindowEnabled(owner); }, [&] {
            check_entry(motion, motion);
            check(!dialog_paint_for_testing(dialog()).clock_running, "an idle prompt stops its frame clock");
            const HWND foreground = GetForegroundWindow();
            animate = motion && !dialog_paint_for_testing(dialog()).limited && GetActiveWindow() == dialog() &&
                (!foreground || foreground == dialog());
            SendMessageW(dialog(), WM_KEYDOWN, VK_ESCAPE, 0);
        }}), "escape cancels");
        check(animated_exits == previous + (animate ? 1u : 0u),
              "ordinary dismissal animates while reduced motion and background dismissal finish immediately");
        check(locked && IsWindowEnabled(owner), "the owner is locked while asking and usable afterwards");
        check(!run(owner, timer, quit, {[] { key(VK_RETURN); }}), "enter lands on Cancel by default");
        check(run(owner, timer, quit, {[] { key(VK_TAB); }, [motion] {
            if (motion) check(save_dialog_for_testing(dialog(), L"dialog-focus.bmp"), "render focused dialog");
            key(VK_RETURN);
        }}), "tab reaches the action");
        check(!run(owner, timer, quit, {[] { key(VK_TAB); }, [] { key(VK_TAB); }, [] { key(VK_SPACE); }}), "tab cycles back to Cancel");
    }
    set_menu_style({true, false, false, true, 1});
    SetFocus(owner);
    Microsoft::WRL::ComPtr<IInvokeProvider> retained;
    float interrupted = 0;
    check(!run(owner, timer, quit, {[&] {
        const HWND prompt = dialog();
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> node;
        node.Attach(dialog_action_for_testing(prompt));
        check(node && SUCCEEDED(node.As(&retained)) && SUCCEEDED(retained->Invoke()),
              "queue the action just before cancellation");
        interrupted = dialog_paint_for_testing(prompt).opacity;
        SendMessageW(prompt, WM_KEYDOWN, VK_ESCAPE, 0);
    }}, false, 95), "cancellation invalidates queued approval even during the first frames");
    check(retained && FAILED(retained->Invoke()), "the previous action loses its provider before a second prompt can open");
    retained.Reset();
    const auto prior = dialog();
    if (prior) {
        const auto entry = dialog_paint_for_testing(prior);
        check(entry.exiting && entry.exit_from == interrupted && entry.opacity == interrupted && !IsWindowEnabled(prior) &&
              GetFocus() == owner, "the exit starts at the current frame after giving focus back");
    }
    check(!run(owner, timer, quit, {[&] {
        check((!prior || !IsWindow(prior)) && IsWindowEnabled(dialog()), "a second prompt immediately replaces the retiring surface");
        SendMessageW(dialog(), WM_QUERYENDSESSION, 0, 0);
    }}, false) && !dialog(), "a session shutdown request cancels immediately without a visual tail");
    RECT client{}, frame{}, base{};
    GetWindowRect(owner, &base);
    check(run(owner, timer, quit, {[&] {
        const HWND fixed_dialog = dialog();
        GetClientRect(fixed_dialog, &client);
        GetWindowRect(fixed_dialog, &frame);
        RECT bounds{};
        SendMessageW(fixed_dialog, WM_NCLBUTTONDBLCLK, HTCAPTION, 0);
        check(!IsZoomed(fixed_dialog) && GetWindowRect(fixed_dialog, &bounds) && EqualRect(&frame, &bounds),
              "double clicking the caption keeps dialog bounds");
        SendMessageW(fixed_dialog, WM_SYSCOMMAND, SC_MAXIMIZE, 0);
        check(!IsZoomed(fixed_dialog) && GetWindowRect(fixed_dialog, &bounds) && EqualRect(&frame, &bounds),
              "dialog ignores maximize commands");
    }, [&] { press(px(60), client.bottom - px(40)); }}), "the action sits on the left");
    check(!run(owner, timer, quit, {[&] {
        check_entry(true, false);
        check(save_dialog_for_testing(dialog(), L"dialog-dark.bmp"), "render dark dialog");
        press(client.right - px(60), client.bottom - px(40));
    }}), "Cancel sits on the right");
    check(!run(owner, timer, quit, {[] { key(VK_TAB); }, [&] {
        PostMessageW(dialog(), WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(client.right - px(60), client.bottom - px(40)));
        PostMessageW(dialog(), WM_LBUTTONUP, 0, MAKELPARAM(px(60), px(20)));
        key(VK_RETURN);
    }}), "pressing Cancel then dragging away disarms the previously focused action");
    check(!run(owner, timer, quit, {[&] { press(px(60), px(20)); }, [] { key(VK_ESCAPE); }}), "clicking the text does nothing");
    check(client.right == px(368) && std::abs((frame.left + frame.right) - (base.left + base.right)) <= 2, "368 DIP wide and centred on its owner");
    check(!run(owner, timer, quit, {[] { key(VK_RIGHT); key(VK_RETURN); }}),
          "Right stays on the right-hand Cancel button instead of arming the action");
    check(run(owner, timer, quit, {[] { key(VK_LEFT); key(VK_LEFT); key(VK_SPACE); }}),
          "repeated Left stays on the left-hand action");
    check(!run(owner, timer, quit, {[&] {
        const HWND prompt = dialog();
        const UINT dpi = GetDpiForWindow(prompt) > 96 ? 96 : 120;
        RECT suggested{}, bounds{};
        GetWindowRect(prompt, &suggested);
        GetClientRect(prompt, &bounds);
        SendMessageW(prompt, WM_KEYDOWN, VK_TAB, 0);
        SendMessageW(prompt, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(px(60), bounds.bottom - px(40)));
        check(GetCapture() == prompt, "capture an action before the DPI change");
        SendMessageW(prompt, WM_DPICHANGED, MAKELONG(dpi, dpi), reinterpret_cast<LPARAM>(&suggested));
        GetClientRect(prompt, &bounds);
        MONITORINFO display{};
        display.cbSize = sizeof display;
        const bool found = GetMonitorInfoW(MonitorFromRect(&suggested, MONITOR_DEFAULTTONEAREST), &display) != FALSE;
        const LONG available = display.rcWork.right - display.rcWork.left - MulDiv(32, dpi, 96);
        const LONG normal = MulDiv(368, dpi, 96);
        check(found && bounds.right == (available < normal ? available : normal) && GetCapture() != prompt,
              "new DPI relays out the prompt inside its work area and cancels the old press");
        SendMessageW(prompt, WM_LBUTTONUP, 0, MAKELPARAM(MulDiv(60, dpi, 96), bounds.bottom - MulDiv(40, dpi, 96)));
        key(VK_RETURN);
    }}), "neither a delayed release nor Enter can approve an interrupted action after rescaling");
    check(!run(owner, timer, {L"请稍等", L"还有对话框或文件选择窗口没有关闭。"}, {[] { key(VK_RETURN); }}), "a notice has one button");
    check(!run(owner, timer, quit, {[&] {
        const HWND window = dialog();
        const LPARAM point = MAKELPARAM(px(60), client.bottom - px(40));
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
        ReleaseCapture();
        SendMessageW(window, WM_LBUTTONUP, 0, point);
        key(VK_ESCAPE);
    }}), "losing capture cancels the pressed action");
    set_menu_style({false, false, false, false, 2});
    DialogText long_action = quit;
    long_action.action = L"确认退出当前应用";
    check(run(owner, timer, long_action, {[&] {
        RECT bounds{};
        GetClientRect(dialog(), &bounds);
        press(bounds.right / 2, bounds.bottom - px(110));
    }}), "a long large-text action spans the full row above Cancel instead of clipping");
    DialogText tall = quit;
    for (int i = 0; i < 150; ++i) tall.body += L"\n模拟确认说明。";
    SetFocus(owner);
    check(run(owner, timer, tall, {[] { key(VK_NEXT); key(VK_END); }, [&] {
        GetClientRect(dialog(), &client);
        press(px(60), client.bottom - px(40));
    }}), "large text scrolls independently and keeps the action visible at the bottom");
    check(GetFocus() == owner, "focus returns to the enabled owner");
    const HWND other = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"other test window", WS_POPUP,
                                       300, 160, 80, 60, nullptr, nullptr, wc.hInstance, nullptr);
    check(other != nullptr, "create an independent focus target");
    if (other) {
        check(!run(owner, timer, quit, {[&] {
            const HWND prompt = dialog();
            ShowWindow(other, SW_SHOW);
            SetFocus(other);
            PostMessageW(prompt, WM_CLOSE, 0, 0);
        }}), "closing a background prompt cancels");
        check(IsWindowEnabled(owner) && GetFocus() == other, "dismissing a background prompt leaves focus in the new window");
        DestroyWindow(other);
    }
    set_menu_style({false, true, true, true, 1});
    check(!run(owner, timer, quit, {[] {
        check_entry(false, false);
        check(erases_with_window_color(), "high contrast erases the dialog with the system background");
        key(VK_RETURN);
    }}), "high contrast keeps Cancel as the default");
    set_menu_style({true, false, false, true, 1});
    ShowWindow(owner, SW_HIDE);
    check(!run(owner, timer, quit, {[&] { GetWindowRect(dialog(), &frame); }, [] { key(VK_ESCAPE); }}), "it also works from the tray with the main window hidden");
    MONITORINFO monitor{};
    monitor.cbSize = sizeof monitor;
    check(GetMonitorInfoW(MonitorFromRect(&frame, MONITOR_DEFAULTTONEAREST), &monitor) &&
          frame.left > monitor.rcWork.left && frame.right < monitor.rcWork.right &&
          std::abs(frame.left + frame.right - monitor.rcWork.left - monitor.rcWork.right) <= 2 &&
          !IsWindowVisible(owner), "centred on the screen, without revealing the main window");
    DestroyWindow(owner);
    DestroyWindow(timer);
    CoUninitialize();
    std::printf("Dialog window: %d failures, %u animated exits, interrupted opacity %.3f.\n", failures, animated_exits, interrupted);
    return failures ? 1 : 0;
}
