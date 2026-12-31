// Native owned-window verification. No AppController, runtime, storage, credentials,
// network or WLAN services are linked or constructed. No bitmap files are created.
#include "info_popover.hpp"
#include "native_pixel_fixture.hpp"
#include "shared_copy.hpp"
#include "shared_tokens.hpp"
#include "szu/win/text.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <dwmapi.h>
#include <initializer_list>
#include <string>
#include <thread>
#include <vector>
#include <wrl/client.h>

using namespace szu;
using namespace szu::app;
using Microsoft::WRL::ComPtr;

namespace {
int checks = 0, failures = 0;
nativepixels::Desktop desktop;
void check(bool pass, const char* message) {
    ++checks;
    if (!pass) { ++failures; std::printf("FAIL: %s\n", message); }
}
void pump() {
    MSG message{};
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&message); DispatchMessageW(&message);
    }
}
template<class Done>
bool pump_until(Done done) {
    const auto deadline = GetTickCount64() + 1500;
    while (!done() && GetTickCount64() < deadline) {
        MsgWaitForMultipleObjectsEx(0, nullptr, 20, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        // Inspect the pose after each dispatched frame. Draining the whole
        // queue may consume the full transition before the next observation.
        MSG message{};
        if (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    return done();
}
void check_closed(InfoPopover& popover) {
    const HWND window = popover.host_window();
    check(!popover.visible() && !popover.host_interactive() && popover.host_focus().empty() &&
          !popover.host_scene().find("info.body") && GetWindowTextLengthW(window) == 0,
          "the explanation and its window title leave automation at dismissal");
    if (popover.closing_for_testing()) {
        check(IsWindowVisible(window) && popover.moving_for_testing() &&
              SendMessageW(window, WM_NCHITTEST, 0, 0) == HTTRANSPARENT &&
              SendMessageW(window, WM_MOUSEACTIVATE, 0, 0) == MA_NOACTIVATE && !popover.scroll(100),
              "the departing surface neither takes focus nor traps pointer or scroll input");
    }
    float last = popover.progress_for_testing();
    bool monotone = true;
    const bool settled = pump_until([&] {
        const float current = popover.progress_for_testing();
        if (current > last) monotone = false;
        last = current;
        return !popover.moving_for_testing();
    });
    check(settled && monotone && !IsWindowVisible(window) && !popover.closing_for_testing(),
          "dismissal runs backwards to a hidden HWND and stops its compositor clock");
}
bool overlaps(RECT a, RECT b) {
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}
bool same(D2D1_RECT_F a, D2D1_RECT_F b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
void inspect(InfoPopover& popover, HWND owner, RECT anchor, RECT context, RECT work,
    const std::wstring& title, const std::wstring& body, const Palette& palette, float text_scale) {
    check(popover.visible(), "popover is visible");
    check(IsWindowEnabled(owner) != FALSE, "owner stays enabled and nonmodal");
    const HWND popup = popover.host_window();
    check(GetWindow(popup, GW_OWNER) == owner, "popover is owned by its test window");
    const auto style = GetWindowLongPtrW(popup, GWL_STYLE), extended = GetWindowLongPtrW(popup, GWL_EXSTYLE);
    check((style & WS_POPUP) && (extended & WS_EX_TOOLWINDOW) && !(extended & WS_EX_TOPMOST), "popover has tool-window rather than global-topmost scope");
    RECT bounds{}, client{}; GetWindowRect(popup, &bounds); GetClientRect(popup, &client);
    check(bounds.left >= work.left && bounds.top >= work.top && bounds.right <= work.right && bounds.bottom <= work.bottom,
        "native popup rectangle stays inside monitor work area");
    check(!overlaps(bounds, anchor) && !overlaps(bounds, context), "native popup avoids the anchor and explained row");
    const auto& scene = popover.host_scene();
    check(scene.layers.size() == 1 && !scene.layers[0].modal, "popover scene has no modal backdrop");
    const auto* title_widget = scene.find("info.title");
    const auto* body_widget = scene.find("info.body");
    const auto* close = scene.find("info.close");
    check(close && close->control == CompactControl::button, "close uses the compact icon and focus treatment");
    check(title_widget && title_widget->text == title && title_widget->role == Role::heading &&
        title_widget->style == TextStyle::headline && !title_widget->scrolls, "shared heading stays fixed");
    check(body_widget && body_widget->text == body && body_widget->role == Role::text && body_widget->scrolls &&
        body_widget->style == TextStyle::callout, "complete shared explanation uses scrolling callout text");
    check(body_widget && body_widget->live && body_widget->name == body &&
          std::count_if(scene.widgets.begin(), scene.widgets.end(), [](const Widget& w) { return w.role == Role::text; }) == 1,
          "one live explanation is available to screen readers regardless of paragraph count");
    if (title_widget && body_widget && close) {
        check(title_widget->rect.left == body_widget->rect.left && title_widget->rect.right + 7.99f <= close->rect.left &&
              title_widget->rect.bottom < body_widget->rect.top && body_widget->rect.top >= close->rect.bottom,
              "anchored heading, full text and close affordance never overlap");
        if (client.right / popover.host_scale() >= 300)
            check(std::any_of(scene.widgets.begin(), scene.widgets.end(), [&](const Widget& w) {
                return w.control == CompactControl::glyph && w.icon == "f.info" && !w.scrolls &&
                       w.rect.right + 12 == title_widget->rect.left && w.role == Role::none;
            }), "decorative information glyph aligns to the heading without a duplicate automation node");
    }
    check(close && close->focusable && close->action && !close->scrolls && close->role == Role::button &&
        close->rect.right - close->rect.left >= tokens::kSizeMinTarget && close->rect.bottom - close->rect.top >= tokens::kSizeMinTarget,
        "fixed close button retains its 44-DIP target");
    const float scale = popover.host_scale();
    if (close) check(close->rect.left >= 0 && close->rect.top >= 0 && close->rect.right <= client.right / scale &&
        close->rect.bottom <= client.bottom / scale, "close target is fully inside the native client");
    check(scene.focus_order().size() == 1 && scene.focus_order()[0]->id == "info.close", "keyboard order exposes one close action");
    check(scene.layers[0].viewport.bottom > scene.layers[0].viewport.top, "scrolling body has readable positive height");
    check(scene.layers[0].viewport.bottom - scene.layers[0].viewport.top >= tokens::kFontCalloutSize * tokens::kFontLineHeight * text_scale,
        "actual wrapped heading leaves at least one complete line of body text");
    const auto previous_frames = popover.frames_for_testing();
    InvalidateRect(popup, nullptr, FALSE);
    UpdateWindow(popup);
    check(popover.frames_for_testing() > previous_frames, "native popover WM_PAINT completes");
    const int x = client.right / 2, y = std::max(1, static_cast<int>(4 * scale));
    const COLORREF expected = to_colorref(palette.role("panelBackground"));
    check(scene.flyout && !popover.acrylic_for_testing(), "disabled transparency uses the opaque panel material");
    COLORREF border = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(popup, DWMWA_BORDER_COLOR, &border, sizeof border)))
        check(border == DWMWA_COLOR_NONE, "DWM does not duplicate the translucent client outline");
    auto matches = [expected](COLORREF pixel) {
        return pixel != CLR_INVALID && std::abs(int(GetRValue(pixel)) - int(GetRValue(expected))) <= 2 &&
            std::abs(int(GetGValue(pixel)) - int(GetGValue(expected))) <= 2 &&
            std::abs(int(GetBValue(pixel)) - int(GetBValue(expected))) <= 2;
    };
    nativepixels::Surface surface;
    const bool began = surface.init(popup, scale * 96, text_scale) && surface.canvas.begin();
    check(began, "initialize a separate WIC target at native client size");
    if (began) {
        if (popover.moving_for_testing()) {
            popover.paint_for_testing(surface.canvas);
            check(surface.canvas.end() && matches(surface.pixel(x, 0)),
                  "opaque fallback starts on the panel background without a premature outline");
            check(pump_until([&] { return !popover.moving_for_testing(); }) && popover.frames_for_testing() > previous_frames + 1,
                  "native appearance advances and stops before the settled outline is sampled");
            const bool ready = surface.canvas.begin();
            check(ready, "begin the settled frame");
            if (!ready) return;
        }
        popover.paint_for_testing(surface.canvas);
        check(surface.canvas.end() && matches(surface.pixel(x, y)), "WIC popover paint follows the passed light/dark palette");
        const auto edge = surface.pixel(x, 0);
        const auto rim = palette.role("panelRim");
        const float ink = rim.r * 255;
        const int blended = static_cast<int>(std::lround(ink * rim.a + GetRValue(expected) * (1 - rim.a)));
        check(edge != CLR_INVALID && std::abs(int(GetRValue(edge)) - blended) <= 2,
              "the single client outline blends over the actual panel surface");
    }
    if (desktop.visible(popup, x, y)) {
        DwmFlush();
        HDC dc = GetDC(popup);
        const COLORREF pixel = dc ? GetPixel(dc, x, y) : CLR_INVALID;
        if (dc) ReleaseDC(popup, dc);
        if (desktop.readable(pixel != CLR_INVALID))
            check(matches(pixel), "native surface paint follows the passed light/dark palette");
    }
}

void check_reversal(InfoPopover& popover, RECT anchor, float dpi, const std::wstring& title, const std::wstring& body) {
    const auto open = [&] {
        return popover.show(title, body, anchor, anchor, make_palette(false, false), dpi, 1.f, false);
    };
    if (!open()) { check(false, "open the reversal fixture"); return; }
    const auto window = popover.host_window();
    const auto viewport = popover.host_scene().layers[0].viewport;
    const bool entered = popover.moving_for_testing();
    nativepixels::Surface surface;
    const bool ready = surface.init(window, dpi);
    const auto pixels = [&]() -> std::vector<COLORREF> {
        if (!ready || !surface.canvas.begin()) return {};
        popover.paint_for_testing(surface.canvas);
        if (!surface.canvas.end()) return {};
        return surface.capture(dpi / 96.f, viewport);
    };
    const auto settled = [&] { return !popover.moving_for_testing(); };
    check(pump_until(settled) && popover.progress_for_testing() == 1, "reach full opacity before reversing");
    const auto full = pixels();
    ComPtr<IRawElementProviderFragment> retained;
    retained.Attach(popover.close_for_testing());
    ComPtr<IInvokeProvider> invoke;
    check(retained && SUCCEEDED(retained.As(&invoke)) && SUCCEEDED(invoke->Invoke()), "queue the previous close provider");
    const auto baseline = popover.frames_for_testing();
    const bool expect_motion = entered && !popover.occluded_for_testing() && !limit_motion();
    popover.dismiss();
    check(!expect_motion || popover.closing_for_testing(), "an unobscured animated entry has a matching exit");
    check(invoke && invoke->Invoke() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE),
          "a retained close button expires before the first departure frame");
    if (popover.closing_for_testing()) {
        check(popover.progress_for_testing() == 1 && IsWindowVisible(window),
              "the first departure pose matches the last presentation");
        check(pump_until([&] { return popover.progress_for_testing() < .72f; }), "advance a native exit");
        const float turning = popover.progress_for_testing();
        if (turning > 0 && turning < 1) {
            const auto partial = pixels();
            check(popover.frames_for_testing() > baseline && !partial.empty() && partial != full,
                  "a real intermediate WM_PAINT changes the body from its full WIC rendering");
            check(open() && popover.host_window() == window && popover.progress_for_testing() == turning &&
                  popover.host_interactive() && pixels() == partial,
                  "reopening reuses the exact departing body pixels and progress on the same HWND");
            popover.dismiss();
            check(popover.closing_for_testing() && popover.progress_for_testing() == turning,
                  "an immediate second reversal starts at the same pose");
            std::printf("info popover: native reversal at %.3f, matched WIC body pixels\n", turning);
        } else {
            std::puts("info popover: no intermediate compositor frame available for the reversal comparison");
        }
    } else {
        std::puts("info popover: motion unavailable or occluded, checked immediate dismissal");
    }
    check_closed(popover);
    check(open() && pump_until(settled) && popover.visible(), "late automation cannot close a new presentation");
    popover.dismiss();
    popover.hide();
    check(!IsWindowVisible(window) && !popover.moving_for_testing() && !popover.host_scene().find("info.body"),
          "owner teardown or anchor loss immediately aborts a pending exit");
    check(open() && pump_until(settled), "reopen before owner minimization");
    popover.dismiss();
    SendMessageW(window, WM_SHOWWINDOW, FALSE, SW_PARENTCLOSING);
    check(!IsWindowVisible(window) && !popover.moving_for_testing(), "minimizing the owner cannot leave a frozen frame");
}

ComPtr<IUIAutomationElement> find_id(IUIAutomation* automation, IUIAutomationElement* root, const wchar_t* id) {
    VARIANT value{}; value.vt = VT_BSTR; value.bstrVal = SysAllocString(id);
    ComPtr<IUIAutomationCondition> condition;
    automation->CreatePropertyCondition(UIA_AutomationIdPropertyId, value, condition.GetAddressOf());
    VariantClear(&value);
    ComPtr<IUIAutomationElement> result;
    if (condition) root->FindFirst(TreeScope_Descendants, condition.Get(), result.GetAddressOf());
    return result;
}
bool name_is(IUIAutomationElement* element, const std::wstring& expected) {
    if (!element) return false;
    BSTR name = nullptr;
    const HRESULT result = element->get_CurrentName(&name);
    const bool equal = SUCCEEDED(result) && name && std::wstring(name, SysStringLen(name)) == expected;
    SysFreeString(name);
    return equal;
}
}  // namespace

int main(int argc, char** argv) {
    if (!desktop.parse(argc, argv)) return 2;
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    check(SUCCEEDED(com), "native UI COM initialization");
    if (FAILED(com)) return 1;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    constexpr wchar_t owner_class[] = L"SZUConnect.InfoPopover.IsolatedTest.v1";
    WNDCLASSEXW window_class{}; window_class.cbSize = sizeof window_class;
    window_class.lpfnWndProc = DefWindowProcW; window_class.hInstance = GetModuleHandleW(nullptr); window_class.lpszClassName = owner_class;
    check(RegisterClassExW(&window_class) != 0, "isolated owner class registration");
    MONITORINFO monitor{}; monitor.cbSize = sizeof monitor;
    check(GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor) != FALSE, "read current monitor work area");
    const RECT work = monitor.rcWork;
    HWND owner = CreateWindowExW(WS_EX_TOOLWINDOW, owner_class, L"Isolated information popover test", WS_OVERLAPPEDWINDOW,
        work.left + 24, work.top + 24, 320, 240, nullptr, nullptr, window_class.hInstance, nullptr);
    check(owner != nullptr, "isolated native owner creation");
    if (!owner) { CoUninitialize(); return 1; }
    ShowWindow(owner, SW_SHOWNOACTIVATE);
    const float dpi = static_cast<float>(GetDpiForWindow(owner)), scale = dpi / 96;
    {
        InfoPopover preview(owner);
        nativepixels::Surface surface;
        RECT client{};
        const bool began = GetClientRect(owner, &client) && preview.layout_for_testing(L"Title", L"Body", 96,
            static_cast<float>(client.right), static_cast<float>(client.bottom)) && surface.init(owner, 96) && surface.canvas.begin();
        check(began, "initialize a windowless explanation preview");
        if (began) {
            const HWND prior = SetFocus(nullptr);
            preview.paint_for_testing(surface.canvas);
            if (prior) SetFocus(prior);
            const auto* button = preview.host_scene().find("info.close");
            check(surface.canvas.end() && button, "paint the windowless close button");
            if (button) {
                const int x = static_cast<int>((button->rect.left + button->rect.right) / 2);
                const int y = static_cast<int>(button->rect.top);
                const COLORREF background = surface.pixel(x, y - 6);
                check(background != CLR_INVALID && surface.pixel(x, y - 2) == background,
                      "a null focus and a null HWND do not produce a keyboard outline");
            }
        }
    }
    {
        InfoPopover popover(owner);
        const char* topics[]{"status", "probe", "auto", "memory", "account", "websites", "records", "network", "area", "addressResolution"};
        int index = 0;
        for (bool dark : {false, true}) for (float text_scale : {1.0f, 1.5f}) for (const char* topic : topics) {
            const std::wstring title = win::widen(copy::text(std::string("info.") + topic + ".title"));
            const std::wstring body = win::widen(copy::text(std::string("info.") + topic + ".body"));
            const int size = static_cast<int>(44 * scale), margin = static_cast<int>(16 * scale);
            const int x = work.left + margin + (index % 3) * (work.right - work.left - 2 * margin - size) / 2;
            const int y = work.top + margin + ((index / 3) % 3) * (work.bottom - work.top - 2 * margin - size) / 2;
            const RECT anchor{x, y, x + size, y + size};
            const RECT context{x - static_cast<int>(140 * scale), y - static_cast<int>(10 * scale), anchor.right, y + static_cast<int>(54 * scale)};
            const auto palette = make_palette(dark, false);
            check(popover.show(title, body, anchor, context, palette, dpi, text_scale, false), "show shared topic on real Windows");
            if (popover.visible()) {
                check(popover.host_focus().empty(), "mouse opening does not claim keyboard focus in an inactive popup");
                inspect(popover, owner, anchor, context, work, title, body, palette, text_scale);
                if (index % 3 == 0) SendMessageW(popover.host_window(), WM_KEYDOWN, VK_ESCAPE, 0);
                else if (index % 3 == 1) { popover.host_activate("info.close"); pump(); }
                else popover.hide();
                check(!popover.visible() && IsWindowEnabled(owner), "Escape, accessible close or hide dismisses without disabling owner");
                check_closed(popover);
            }
            ++index;
        }
        const int center_x = (work.left + work.right) / 2, center_y = (work.top + work.bottom) / 2;
        const RECT anchor{center_x, center_y, center_x + static_cast<int>(44 * scale), center_y + static_cast<int>(44 * scale)};
        const std::wstring title = win::widen(copy::text("info.network.title"));
        const std::wstring body = win::widen(copy::text("info.network.body"));
        check_reversal(popover, anchor, dpi, title, body);
        check(popover.show(title, body, anchor, anchor, make_palette(false, false), dpi, 1.f, false, true),
              "glass request permits a native backdrop or an opaque fallback");
        int material = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(popover.host_window(), 38, &material, sizeof material)))
            check(material == (popover.acrylic_for_testing() && !popover.untinted_for_testing() ? 3 : 1), "system and drawing material agree");
        const auto contrast = make_palette(false, true);
        check(popover.show(title, body, anchor, anchor, contrast, dpi, 1.f, false, true) &&
              !popover.acrylic_for_testing() && to_colorref(popover.host_scene().backdrop(contrast, false)) == GetSysColor(COLOR_WINDOW),
              "high contrast removes glass from an already visible explanation");
        check(!popover.moving_for_testing(), "contrast changes finish an in-flight appearance");
        popover.hide();
        check(popover.show(title, body, anchor, anchor, contrast, dpi, 1.f, false, true) &&
              !popover.moving_for_testing() && !popover.acrylic_for_testing(), "high contrast starts opaque and fully settled");
        if (const auto* close = popover.host_scene().find("info.close")) {
            const auto window = popover.host_window();
            const auto& viewport = popover.host_scene().layers[0].viewport;
            const auto point = MAKELPARAM(static_cast<int>((viewport.left + 4) * scale),
                                          static_cast<int>((viewport.top + 4) * scale));
            SendMessageW(window, WM_MOUSEMOVE, 0, point);
            UpdateWindow(window);
            const auto idle = popover.frames_for_testing();
            SendMessageW(window, WM_MOUSEMOVE, 0, point);
            SendMessageW(window, WM_KEYDOWN, VK_HOME, 0);
            UpdateWindow(window);
            check(popover.frames_for_testing() == idle, "static text and an unchanged scroll position do not redraw the popup");
            const auto& r = close->rect;
            const auto close_point = MAKELPARAM(static_cast<int>((r.left + r.right) * scale / 2),
                                                static_cast<int>((r.top + r.bottom) * scale / 2));
            SendMessageW(window, WM_MOUSEMOVE, 0, close_point);
            UpdateWindow(window);
            check(popover.frames_for_testing() > idle, "entering the close button still repaints its hover state");
            check(close->look.sampled && close->look.hover > .99f && close->look.press < .01f && !popover.moving_for_testing(),
                  "high contrast applies close hover feedback immediately without starting a clock");
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, close_point);
            UpdateWindow(window);
            check(close->look.press > .99f && !popover.moving_for_testing(),
                  "a high contrast press reaches its final appearance on the first paint");
            SendMessageW(window, WM_LBUTTONUP, 0, point);
            UpdateWindow(window);
            check(close->look.press < .01f && close->look.hover < .01f && !popover.moving_for_testing(),
                  "releasing elsewhere leaves neither a hot button nor scheduled frames");
            const auto released = popover.frames_for_testing();
            SendMessageW(window, WM_MOUSEMOVE, 0, point);
            UpdateWindow(window);
            check(popover.visible() && popover.frames_for_testing() == released,
                  "releasing over the body without a final move already cleared the close hover");
        }
        popover.dismiss();
        check(!IsWindowVisible(popover.host_window()) && !popover.moving_for_testing(),
              "high contrast closes immediately without fading or leaving a frame subscription");
        check(popover.show(title, body, anchor, anchor, make_palette(false, false), dpi, 1.5f, true),
            "keyboard opening activates the explanation close target");
        check(popover.host_focus() == "info.close", "active popup reports its actual keyboard focus");
        for (const auto held : {VK_RETURN, VK_SPACE, VK_ESCAPE})
            SendMessageW(popover.host_window(), WM_KEYDOWN, held, 1L << 30);
        check(popover.visible() && popover.host_focus() == "info.close",
              "held activation and dismissal keys do not immediately close the focused explanation");
        if (const auto* button = popover.host_scene().find("info.close")) {
            const auto r = button->rect;
            const auto point = MAKELPARAM(static_cast<int>((r.left + r.right) * scale / 2), static_cast<int>((r.top + r.bottom) * scale / 2));
            const auto window = popover.host_window();
            if (popover.moving_for_testing()) {
                RECT frame{};
                GetWindowRect(window, &frame);
                const float pivot = std::clamp(((anchor.left + anchor.right) * .5f - frame.left) / scale,
                                               0.f, (frame.right - frame.left) / scale);
                const float initial_right = pivot + (r.right - pivot) * .972f;
                if ((r.right - initial_right) * scale > 3) {
                    const auto outside = MAKELPARAM(static_cast<int>((initial_right + r.right) * scale / 2), HIWORD(point));
                    SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, outside);
                    check(GetCapture() != window && popover.moving_for_testing(),
                          "the final close target cannot intercept a press beyond its animated edge");
                }
            }
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
            SendMessageW(window, WM_CANCELMODE, 0, 0);
            SendMessageW(window, WM_LBUTTONUP, 0, point);
            check(popover.visible() && GetCapture() != window, "cancelling a press prevents a delayed mouse-up from closing the tip");
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
            check(GetCapture() == window, "pressed close button tracks a drag outside");
            if (GetCapture() == window) ReleaseCapture();
            SendMessageW(window, WM_LBUTTONUP, 0, point);
            check(popover.visible(), "a stale release after losing capture cannot close the explanation");
            check(pump_until([&] { return !popover.moving_for_testing(); }), "settle before clicking close");
            const bool had_foreground = GetForegroundWindow() == window;
            SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, point);
            SendMessageW(window, WM_LBUTTONUP, 0, point);
            check(!popover.visible() && GetCapture() != window && (!had_foreground || GetFocus() == owner),
                  "a fresh click releases capture and returns focus before the tail finishes");
            check_closed(popover);
        }
        popover.hide(true);
        std::wstring long_body;
        for (int repeat = 0; repeat < 20; ++repeat) long_body += win::widen(copy::text("info.network.body")) + L"\n\n";
        check(popover.show(title, long_body, anchor, anchor, make_palette(false, false), dpi, 1.5f, false), "show a deliberately long isolated explanation");
        if (popover.visible()) {
            const auto* close = popover.host_scene().find("info.close");
            const auto* heading = popover.host_scene().find("info.title");
            const auto close_before = close ? popover.host_scene().visible_rect(*close) : D2D1_RECT_F{};
            const auto title_before = heading ? popover.host_scene().visible_rect(*heading) : D2D1_RECT_F{};
            const auto& layer = popover.host_scene().layers[0];
            check(layer.content_height > layer.viewport.bottom - layer.viewport.top, "long body requires scrolling");
            check(popover.scroll(1.0e6f) && popover.host_scene().layers[0].scroll > 0, "long body scroll reaches lower paragraphs");
            check(close && heading && same(close_before, popover.host_scene().visible_rect(*close)) &&
                same(title_before, popover.host_scene().visible_rect(*heading)), "scrolling never moves the heading or close target");
            SendMessageW(popover.host_window(), WM_KEYDOWN, VK_HOME, 0);
            check(popover.host_scene().layers[0].scroll == 0, "Home returns the explanation to its first paragraph");
            SendMessageW(popover.host_window(), WM_KEYDOWN, VK_END, 0);
            check(popover.host_scene().layers[0].scroll > 0, "End reaches the last paragraph");
            check(popover.show(title, long_body, anchor, anchor, make_palette(true, false), dpi, 1.0f, false) &&
                popover.host_scene().layers[0].scroll > 0, "same explanation preserves scrolling during theme/text reflow");
            ComPtr<IRawElementProviderFragment> retained;
            retained.Attach(popover.close_for_testing());
            ComPtr<IInvokeProvider> invoke;
            check(retained && SUCCEEDED(retained.As(&invoke)) && SUCCEEDED(invoke->Invoke()),
                "queue close for the current explanation");
            check(popover.show(title + L" (fixture)", long_body + L"\nfixture", anchor, anchor, make_palette(false, false), dpi, 1.0f, false) &&
                popover.host_scene().layers[0].scroll == 0, "different explanation starts at its first paragraph");
            pump();
            check(popover.visible() && invoke && invoke->Invoke() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE),
                "a queued close and the previous provider cannot dismiss the replacement explanation");
            retained.Reset();
            retained.Attach(popover.close_for_testing());
            invoke.Reset();
            check(retained && SUCCEEDED(retained.As(&invoke)) && SUCCEEDED(invoke->Invoke()),
                "queue close immediately before hiding the explanation");
            popover.hide();
            check(popover.show(title + L" (fixture)", long_body + L"\nfixture", anchor, anchor, make_palette(false, false), dpi, 1.0f, false),
                "reopen the same explanation");
            pump();
            check(popover.visible() && invoke && invoke->Invoke() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE),
                "queued close and stale provider are invalid after a hide and reopen");
            SendMessageW(popover.host_window(), WM_ACTIVATE, WA_INACTIVE, 0);
            check(!popover.visible(), "deactivation outside the owner dismisses the explanation");
        }
        check(popover.show(title, body, anchor, anchor, make_palette(false, false), dpi, 1.0f, false), "show explanation for a native UIA client");
        if (popover.visible()) {
            struct Result { bool available = false, root_name = false, root_id = false, title = false, body = false, close = false, invoked = false; } result;
            std::atomic<bool> done = false;
            const HWND popup = popover.host_window();
            std::thread reader([&] {
                const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
                if (SUCCEEDED(initialized)) {
                    {
                        ComPtr<IUIAutomation> automation;
                        ComPtr<IUIAutomationElement> root;
                        if (SUCCEEDED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER,
                            IID_PPV_ARGS(automation.GetAddressOf()))) && SUCCEEDED(automation->ElementFromHandle(popup, root.GetAddressOf()))) {
                            result.available = true;
                            result.root_name = name_is(root.Get(), title);
                            BSTR automation_id = nullptr;
                            result.root_id = SUCCEEDED(root->get_CurrentAutomationId(&automation_id)) && automation_id &&
                                std::wstring(automation_id, SysStringLen(automation_id)) == L"SZUConnect.InfoPopover";
                            SysFreeString(automation_id);
                            const auto title_element = find_id(automation.Get(), root.Get(), L"info.title");
                            const auto body_element = find_id(automation.Get(), root.Get(), L"info.body");
                            const auto close_element = find_id(automation.Get(), root.Get(), L"info.close");
                            result.title = name_is(title_element.Get(), title); result.body = name_is(body_element.Get(), body);
                            CONTROLTYPEID type = 0;
                            result.close = close_element && SUCCEEDED(close_element->get_CurrentControlType(&type)) && type == UIA_ButtonControlTypeId;
                            ComPtr<IUnknown> pattern;
                            ComPtr<IUIAutomationInvokePattern> invoke;
                            result.invoked = close_element && SUCCEEDED(close_element->GetCurrentPattern(UIA_InvokePatternId, pattern.GetAddressOf())) &&
                                pattern && SUCCEEDED(pattern.As(&invoke)) && SUCCEEDED(invoke->Invoke());
                        }
                    }
                    CoUninitialize();
                }
                done = true;
            });
            // UIA runs on a separate COM thread; keep its native provider's window responsive.
            // CTest bounds the whole executable if a platform COM call fails to return.
            while (!done) { pump(); MsgWaitForMultipleObjects(0, nullptr, FALSE, 10, QS_ALLINPUT); }
            reader.join(); pump();
            check(result.root_name && result.root_id, "native UIA root identifies the current explanation rather than the main window");
            check(result.available && result.title && result.body && result.close, "native UIA exposes complete title, body and close button");
            check(result.invoked && !popover.visible(), "native UIA Invoke closes the owned explanation window");
            check_closed(popover);
        }
        popover.hide(); popover.hide();
        check(IsWindowEnabled(owner), "idempotent hide preserves owner state");
    }
    DestroyWindow(owner); UnregisterClassW(owner_class, window_class.hInstance);
    CoUninitialize();
    std::printf("native info popover: %d checks, %d failures; actual DPI %.0f; no data/network services\n", checks, failures, dpi);
    return desktop.finish(failures);
}
