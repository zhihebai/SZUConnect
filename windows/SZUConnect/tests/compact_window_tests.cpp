#include "compact_window.hpp"
#include "compact_motion.hpp"
#include "tray_transition_tests.hpp"
#include <cstdio>

using namespace szu::app;

namespace {
int failures = 0, checks = 0;
void expect(bool result, const char* name) {
    ++checks;
    if (!result) { ++failures; std::fprintf(stderr, "%s\n", name); }
}
bool contains(RECT work, RECT frame) {
    return frame.left >= work.left && frame.right <= work.right && frame.top >= work.top && frame.bottom <= work.bottom
        && frame.right > frame.left && frame.bottom > frame.top;
}
motion::Bounds bounds(RECT frame) {
    return {double(frame.left), double(frame.top), double(frame.right - frame.left), double(frame.bottom - frame.top)};
}

void check_drag_geometry() {
    constexpr motion::PanelPull pull{{112., 112.}, {100., 100., 540., 440.}};
    constexpr SIZE measured{540, 481};
    constexpr POINT cursor{240, 150};
    constexpr RECT large{0, 0, 1920, 1080}, narrow_display{-520, -120, 0, 308};
    constexpr RECT borders{-12, -12, 12, 12};
    const auto first = CompactWindow::dragged_frame(pull, cursor, 144, {540, 0}, borders, large);
    expect(first.left == 210 && first.top == 132 && first.right == 1044 && first.bottom == 804,
           "first detach keeps the grip and restores the sides and bottom once");
    const auto held = CompactWindow::dragged_frame(pull, cursor, 144, measured, borders, large);
    expect(held.left == first.left && held.top == first.top && held.right == first.right && held.bottom == 866,
           "detached height rounds up once after adding the caption");
    const auto clipped = CompactWindow::dragged_frame(pull, {-140, 0}, 144, measured, borders, narrow_display);
    expect(clipped.left == -502 && clipped.top == -102 && clipped.right == -18 && clipped.bottom == 290,
           "same-DPI short display clamps both axes inside the work area");
    const auto scaled = CompactWindow::dragged_frame(pull, {-140, 0}, 96, measured, {-8, -8, 8, 8}, narrow_display);
    expect(scaled.left == -508 && scaled.top == -108 && scaled.right == -12 && scaled.bottom == 296,
           "second DPI pass uses the destination inset even on a negative display");
    const auto restored = CompactWindow::dragged_frame(pull, {320, 200}, 144, measured, borders, large);
    expect(restored.left - held.left == 80 && restored.top - held.top == 50 &&
           restored.right - held.right == 80 && restored.bottom - held.bottom == 50,
           "return from a clipped display recovers the measured client and the original grip");
    const auto other = CompactWindow::dragged_frame(pull, {-900, -520}, 120, measured,
                                                    {-10, -10, 10, 10}, {-1500, -800, 0, 300});
    expect(other.left == -925 && other.top == -535 && other.right == -230 && other.bottom == 77,
           "unclipped mixed-DPI drag uses destination borders without adding a native caption");
}

int close_requests = 0;
LRESULT CALLBACK frame_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_NCCALCSIZE) return CompactWindow::calculate_client(window, wparam, lparam);
    if (message == WM_CLOSE) { ++close_requests; return 0; }
    return DefWindowProcW(window, message, wparam, lparam);
}

void check_frame(HWND window, bool attached) {
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(window, GWL_STYLE));
    expect((style & (WS_POPUP | WS_CAPTION | WS_CHILD)) == WS_POPUP, "top-level host has no native caption");
    const DWORD required = attached ? CompactWindow::host_style & ~WS_THICKFRAME : CompactWindow::host_style;
    expect((style & CompactWindow::host_style) == required, "only the independent window owns resize borders");
    expect(GetAncestor(window, GA_ROOT) == window && GetSystemMenu(window, FALSE), "top-level system menu remains available");
    RECT outer{}, client{};
    GetWindowRect(window, &outer);
    GetClientRect(window, &client);
    expect(client.right == outer.right - outer.left && client.bottom == outer.bottom - outer.top,
           "the main surface fills the frame including the resize hit area");
    auto rect = outer;
    SendMessageW(window, WM_NCCALCSIZE, FALSE, reinterpret_cast<LPARAM>(&rect));
    expect(rect.top == outer.top && rect.right - rect.left == client.right && rect.bottom - rect.top == client.bottom,
           "both non-client size contracts agree on the full client title area");
    const int before = close_requests;
    SendMessageW(window, WM_SYSCOMMAND, SC_CLOSE, 0);
    expect(IsWindow(window) && close_requests == before + 1, "system close goes through the application close guard once");
}

void hidden_window() {
    WNDCLASSW wc{};
    wc.lpfnWndProc = frame_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SZUConnect.CompactWindow.Tests";
    expect(RegisterClassW(&wc) != 0, "register test host");
    HWND window = CreateWindowExW(0, wc.lpszClassName, L"", CompactWindow::host_style,
                                   0, 0, CompactWindow::width, CompactWindow::height, nullptr, nullptr, wc.hInstance, nullptr);
    expect(window != nullptr, "create isolated hidden window");
    if (!window) return;
    MONITORINFO screen{};
    screen.cbSize = sizeof screen;
    GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &screen);
    const auto work = screen.rcWork;
    CompactWindow panel;
    const POINT icon{(work.left + work.right) / 2, work.bottom - 1};
    panel.anchor(icon, {16, 16});
    panel.prepare(window, true, false);
    RECT initial{}, inner{};
    GetWindowRect(window, &initial);
    GetClientRect(window, &inner);
    const auto dpi = GetDpiForWindow(window);
    const auto size = CompactWindow::outer_size(window, dpi, CompactWindow::width, CompactWindow::height);
    expect(contains(work, initial) && !IsWindowVisible(window), "hidden placement inside work area");
    auto layout = panel.tray_layout(window);
    expect(layout && layout->has_symbol && layout->panel == bounds(initial), "initial layout uses the actual frame");
    expect((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0, "attached tool style");
    check_frame(window, true);
    expect(initial.right - initial.left == inner.right && initial.bottom - initial.top == inner.bottom,
           "no non-client strip around the tray glass");
    if (work.right - work.left >= size.cx + 2 * MulDiv(CompactWindow::inset, dpi, 96))
        expect(inner.right == static_cast<LONG>(std::ceil(double(CompactWindow::width) * dpi / 96)), "exact client width");
    if (work.bottom - work.top >= size.cy + 2 * MulDiv(CompactWindow::inset, dpi, 96))
        expect(inner.bottom == static_cast<LONG>(std::ceil(double(CompactWindow::height) * dpi / 96)), "exact client height");
    expect(CompactWindow::same_app(window) && !CompactWindow::same_app(nullptr), "foreground owner predicate");
    expect(!CompactWindow::has_visible_owner_popup(window), "no owned popups");
    expect(!panel.begin_reveal(window, true, false) && !panel.animating() && panel.alpha() == 1,
           "reduced motion skips reveal and its timer");
    expect(!panel.begin_reveal(window, false, false, true) && !panel.revealing_tool() && panel.tool_scale() == 1,
           "reduced motion leaves utility content at its final size");
    for (int pass = 0; pass < 2; ++pass) {
        const bool allowed = !limit_motion();
        expect(panel.begin_reveal(window, false, true, true) == allowed && panel.revealing_tool() == allowed,
               "utility reveal follows the same policy on a fresh and a reused window");
        panel.tool_presented();
        expect(panel.alpha() == (allowed ? 0.f : 1.f) && panel.tool_scale() == (allowed ? .97f : 1.f),
               "the utility starts with the hidden frame, not the independent panel's opacity floor");
        if (pass) panel.stop_animation(window);
        else panel.finish_reveal(window);
        RECT after{};
        GetWindowRect(window, &after);
        expect(!panel.revealing_tool() && !panel.animating() && !panel.tracking(CompactWindow::Track::window) &&
               panel.alpha() == 1 && panel.tool_scale() == 1 && EqualRect(&initial, &after) && !IsWindowVisible(window),
               "interrupting the utility leaves no timer, transform or frame move");
    }
    for (bool attached : {true, false}) {
        const bool allowed = !limit_motion();
        expect(panel.begin_reveal(window, attached, true) == allowed, "reveal follows energy and remote-session policy");
        expect(panel.animating() == allowed && !panel.resizing() && panel.alpha() >= 0.7f &&
               (panel.alpha() < 1) == allowed, "first frame is readable before showing");
        panel.finish_reveal(window);
        panel.finish_reveal(window);
        expect(!panel.animating() && panel.alpha() == 1 && !panel.animate(window), "interaction cancels only the pending reveal");
        panel.begin_reveal(window, attached, true);
        expect(!panel.begin_reveal(window, attached, false) && !panel.animating() && panel.alpha() == 1,
               "late policy change cancels the reveal");
        panel.begin_reveal(window, attached, true);
        expect(!panel.animate(window) && !panel.animating() && panel.alpha() == 1,
               "hidden first frame discards a queued callback");
        RECT after{};
        GetWindowRect(window, &after);
        expect(EqualRect(&initial, &after) && !IsWindowVisible(window), "reveal cannot move the window or reveal its HWND");
    }
    panel.fit_content(window, true, true, 427, true);
    RECT expanded{};
    GetWindowRect(window, &expanded);
    expect(contains(work, expanded) && bounds(expanded).height >= bounds(initial).height, "expand while anchored");
    layout = panel.tray_layout(window);
    expect(layout && layout->panel == bounds(expanded), "expansion uses current bounds");
    expect(!panel.animating() && !panel.animate(window), "no animation timer while hidden");
    const POINT shifted{std::max(work.left, icon.x - 10), icon.y};
    panel.reanchor(shifted, {20, 20});
    layout = panel.tray_layout(window);
    expect(layout && layout->origin == motion::Point{double(shifted.x), double(shifted.y)} &&
           layout->panel == bounds(expanded), "before the next layout, close from the live frame");
    panel.prepare(window, true, false);
    RECT moved{};
    GetWindowRect(window, &moved);
    expect(contains(work, moved) && bounds(moved).height == bounds(expanded).height, "reanchor preserves expansion");
    panel.fit_content(window, true, true, 427, false);
    GetWindowRect(window, &expanded);
    panel.prepare(window, true, true);
    RECT sheet{};
    GetWindowRect(window, &sheet);
    expect(contains(work, sheet), "fit larger form to work area");
    expect(!panel.tray_layout(window), "utility form is not a tray transition");
    panel.prepare(window, true, false);
    RECT restored{};
    GetWindowRect(window, &restored);
    expect(EqualRect(&restored, &expanded), "restore prior panel geometry");
    panel.reset(window);
    panel.prepare(window, false, false);
    panel.reanchor(icon, {16, 16});
    expect(!panel.tray_layout(window), "independent windows ignore tray updates");
    expect((GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_APPWINDOW) != 0, "detached app style");
    check_frame(window, false);
    for (UINT density : {96u, 120u, 144u, 192u}) {
        const auto size_at_dpi = CompactWindow::outer_size(window, density, 451, 481);
        const auto projected = CompactWindow::dragged_frame({{12, 12}, {0, 0, 451, 440}}, {200, 200}, density,
                                                            {451, 481}, {}, {0, 0, 2400, 1600});
        expect(projected.right - projected.left == size_at_dpi.cx && projected.bottom - projected.top == size_at_dpi.cy,
               "cross-display drag uses the same outer size as native content layout");
    }
    RECT compact{};
    GetWindowRect(window, &compact);
    panel.toggle_width(window, true);
    RECT split{};
    GetWindowRect(window, &split);
    expect(contains(work, split) && split.right - split.left >= initial.right - initial.left, "split width");
    panel.toggle_width(window, false);
    GetWindowRect(window, &restored);
    expect(restored.right - restored.left == compact.right - compact.left, "restore compact width");
    RECT client{};
    GetClientRect(window, &client);
    if (compact.right - compact.left == CompactWindow::outer_size(window, dpi, CompactWindow::width, CompactWindow::height).cx)
        expect(client.right == inner.right, "same content width with or without resize borders");
    panel.set_text_scale(1.5f);
    expect(panel.panel_width() == 540, "panel follows the system text setting");
    panel.set_text_scale(2.25f);
    expect(panel.panel_width() == 810 && CompactWindow::utility_width == 460, "tools keep their width");
    panel.set_text_scale(1.f);
    expect(panel.panel_width() == 360, "restore standard text setting without rounding drift");
    expect(!panel.start_track(nullptr, CompactWindow::Track::signal), "missing window cannot start a frame clock");
    expect(panel.start_track(window, CompactWindow::Track::signal) &&
           panel.start_track(window, CompactWindow::Track::popup), "two tracks can share one frame clock");
    panel.stop_track(CompactWindow::Track::signal);
    expect(panel.tracking(CompactWindow::Track::popup) && !panel.tracking(CompactWindow::Track::signal),
           "stopping a signal leaves the active popup clock intact");
    panel.stop_track(CompactWindow::Track::popup);
    expect(!panel.take_frame(0) && !panel.tracking(CompactWindow::Track::popup), "reject stale frame after stop");
    const auto wait_frame = [&] {
        MSG msg{};
        const auto end = GetTickCount64() + 1500;
        do {
            if (PeekMessageW(&msg, window, CompactWindow::frame_message, CompactWindow::frame_message, PM_REMOVE)) {
                if (panel.take_frame(msg.wParam)) return msg.wParam;
            } else Sleep(1);
        } while (GetTickCount64() < end);
        return WPARAM{};
    };
    WPARAM previous = 0;
    for (int i = 0; i < 4; ++i) {
        expect(panel.start_track(window, CompactWindow::Track::popup), "restart compositor clock");
        expect(!panel.take_frame(previous), "closed animation message cannot consume the next frame");
        const auto current = wait_frame();
        expect(current != 0 && current != previous, "restarted animation receives a new frame");
        panel.stop_track(CompactWindow::Track::popup);
        expect(!panel.take_frame(current), "stop retires the compositor ticket");
        previous = current;
    }
    panel.reset(window);
    expect(!IsWindowVisible(window) && !panel.dragging() && !panel.animating(), "closed state");
    DestroyWindow(window);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}
}  // namespace

int main() {
    motion::test_tray_transition(expect);
    check_drag_geometry();
    // At Bezier parameter 1/2, cubic-bezier(0,0,0,1) has x=1/8, y=1/2.
    expect(CompactWindow::tool_opacity(0) == 0 && CompactWindow::tool_opacity(.167 / 8) == .5f &&
           CompactWindow::tool_opacity(.166) < 1 && CompactWindow::tool_opacity(.167) == 1 &&
           CompactWindow::tool_opacity(1) == 1, "utility entry follows the 167 ms easing curve");
    constexpr RECT primary{0, 0, 1920, 1040};
    constexpr RECT left{-1920, -400, -40, 680};
    constexpr RECT upper{-400, -1720, 2160, -320};
    constexpr RECT tiny_work{27, 79, 240, 274};
    constexpr SIZE normal{316, 171};
    const RECT bottom = CompactWindow::place({1840, 1060}, normal, primary, 8);
    expect(bottom.right == 1912 && bottom.bottom == 1032 && bottom.left == 1596, "bottom right");
    const RECT margin = CompactWindow::place({1850, 1060}, {360, 168}, primary, CompactWindow::inset);
    expect(margin.right == 1908 && margin.bottom == 1028 && margin.left == 1548 &&
           margin.top == 860, "standard panel leaves twelve DIP on both edges");
    const RECT expanded = CompactWindow::place({1840, 1060}, {316, 435}, primary, 8);
    expect(expanded.bottom == bottom.bottom && expanded.left == bottom.left, "expand toward work area");
    const RECT top = CompactWindow::place({1200, -1725}, normal, upper, 8);
    expect(top.top == -1712 && top.left == 1042, "top taskbar");
    const RECT side = CompactWindow::place({-10, 40}, normal, left, 8);
    expect(side.right == -48 && side.top == -45, "side taskbar");
    const RECT other_side = CompactWindow::place({-1928, 40}, normal, left, 8);
    expect(other_side.left == -1912 && other_side.top == -45, "left taskbar");
    const RECT tiny = CompactWindow::fit({-100, -200, 1000, 1800}, tiny_work, 8);
    expect(tiny.left == 35 && tiny.right == 232 && tiny.top == 87 && tiny.bottom == 266, "small work area");

    for (const auto work : {primary, left, upper, tiny_work, RECT{-2, 0, -1, 1}}) {
        for (const auto dpi : {96, 105, 120, 141, 144, 168, 192, 240, 288, 384}) {
            const auto px = [dpi](int value) -> LONG { return MulDiv(value, dpi, 96); };
            for (const auto size : {SIZE{px(300), px(163)}, SIZE{px(300), px(427)}, SIZE{px(680), px(560)},
                     SIZE{px(360), px(168)}, SIZE{px(360), px(481)}, SIZE{px(780), px(485)}, SIZE{px(810), px(760)}}) {
                for (const LONG x : {work.left - 12, work.left + 10, (work.left + work.right) / 2, work.right + 24}) {
                    for (const LONG y : {work.top - 12, work.top + 10, (work.top + work.bottom) / 2, work.bottom + 24}) {
                        const RECT result = CompactWindow::place({x, y}, size, work, px(8), dpi);
                        expect(contains(work, result), "fits work area");
                        const SIZE measured{result.right - result.left, result.bottom - result.top};
                        const RECT again = CompactWindow::place({x, y}, measured, work, px(8), dpi);
                        expect(EqualRect(&result, &again), "stable placement");
                    }
                }
            }
            const double scale = dpi / 96.;
            const motion::PanelPull pull{{-200., 300.}, {-300., 260., 300., 163.}};
            const auto below = pull.update({-200. + std::floor(17. * scale) / scale, 300.}, false, 0.);
            const auto crossing = pull.update({-218., 300.}, false, 0.);
            expect(!below.detached && crossing.detached && crossing.frame.left == -318., "18 DIP threshold");
            expect(pull.update({-200., 300.}, true, 0.).detached, "detached on return");
            const POINT cursor{work.left + 103, work.bottom - 71};
            const auto point = CompactWindow::dragged_origin(pull, cursor, dpi);
            expect(cursor.x - point.x == px(100) && cursor.y - point.y == px(40), "cross-DPI title bar grip");
        }
    }
    hidden_window();
    std::printf("compact window: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
