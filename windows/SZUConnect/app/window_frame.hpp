#pragma once

#include <windows.h>
#include <dwmapi.h>

#include "theme.hpp"

namespace szu::app {

// Best-effort untinted blur. Both windows paint the same translucent tint.
// The system backdrop is still available when this composition mode is absent.
inline bool set_panel_blur(HWND window, bool enabled) noexcept {
    struct Accent { int state, flags; DWORD tint; int animation; } policy{enabled ? 3 : 0, 0, 0, 0};
    struct Attribute { int attribute; void* data; SIZE_T length; } attr{19, &policy, sizeof policy};
    using Apply = BOOL(WINAPI*)(HWND, Attribute*);
    static const auto apply = reinterpret_cast<Apply>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetWindowCompositionAttribute"));
    return apply && apply(window, &attr);
}

constexpr DWM_WINDOW_CORNER_PREFERENCE window_corners(bool high_contrast) noexcept {
    return high_contrast ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
}

// The detached host reuses the popup HWND. Change its band only when crossing
// that boundary, without activating it or moving the pointer's capture target.
inline void set_tray_frame(HWND hwnd, bool pinned, bool high_contrast) noexcept {
    const bool was_pinned = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (was_pinned != pinned)
        SetWindowPos(hwnd, pinned ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!was_pinned && !pinned) return;
    const COLORREF desired = pinned && !high_contrast ? DWMWA_COLOR_NONE : DWMWA_COLOR_DEFAULT;
    COLORREF current{};
    if (was_pinned != pinned || (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &current, sizeof current)) &&
                                  current != desired))
        DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &desired, sizeof desired);
}

inline void apply_window_frame(HWND hwnd, const Palette& palette) noexcept {
    const BOOL immersive = palette.dark && !palette.high_contrast;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &immersive, sizeof immersive);
    // Leave the non-client hit area and snapped/maximized geometry to Windows.
    const auto corners = window_corners(palette.high_contrast);
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
}

inline void apply_flyout_frame(HWND hwnd, const Palette& palette) noexcept {
    apply_window_frame(hwnd, palette);
    const COLORREF border = DWMWA_COLOR_NONE;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof border);
}

/// 浮层完成首帧绘制后再显示，避免黑底闪烁。
inline void show_painted(HWND hwnd, int command) noexcept {
    constexpr DWORD cloak = 13;   // DWMWA_CLOAK
    BOOL hidden = TRUE;
    const bool cloaked = SUCCEEDED(DwmSetWindowAttribute(hwnd, cloak, &hidden, sizeof hidden));
    ShowWindow(hwnd, command);
    UpdateWindow(hwnd);
    if (!cloaked) return;
    DwmFlush();
    hidden = FALSE;
    DwmSetWindowAttribute(hwnd, cloak, &hidden, sizeof hidden);
}

}  // namespace szu::app
