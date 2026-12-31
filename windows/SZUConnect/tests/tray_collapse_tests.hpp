#pragma once

#include <cmath>
#include <limits>
#include <string>
#include <vector>

std::vector<DWORD> tray_pixels(HICON icon, int size) {
    ICONINFO info{};
    if (!icon || !GetIconInfo(icon, &info)) return {};
    BITMAPINFO bitmap{};
    bitmap.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmap.bmiHeader.biWidth = size;
    bitmap.bmiHeader.biHeight = -size;
    bitmap.bmiHeader.biPlanes = 1;
    bitmap.bmiHeader.biBitCount = 32;
    std::vector<DWORD> pixels(static_cast<std::size_t>(size * size));
    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc || !info.hbmColor || GetDIBits(dc, info.hbmColor, 0, size, pixels.data(), &bitmap, DIB_RGB_COLORS) != size)
        pixels.clear();
    if (dc) DeleteDC(dc);
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    return pixels;
}

bool points_to(const std::vector<DWORD>& pixels, int size, UINT edge, bool dark) {
    if (pixels.size() != static_cast<std::size_t>(size * size)) return false;
    double weight = 0, orientation = 0;
    bool opaque = false;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            const auto p = pixels[static_cast<std::size_t>(y * size + x)];
            const auto alpha = p >> 24;
            if (alpha > 200) {
                opaque = true;
                if (((p & 255) > 128) != dark) return false;
            }
            const double u = (2 * x + 1.0) / size - 1;
            const double v = (2 * y + 1.0) / size - 1;
            const bool side = edge == ABE_LEFT || edge == ABE_RIGHT;
            const double normal = (side ? u : v) * (edge == ABE_LEFT || edge == ABE_TOP ? -1 : 1);
            // The tip points out at the center. The two arms point inward further from center.
            orientation += alpha * normal * (.30 - std::abs(side ? v : u));
            weight += alpha;
        }
    }
    return opaque && orientation > .012 * weight;
}

void collapse_glyphs() {
    TrayGlyphs icons;
    for (const int size : {16, 24, 32, 48}) {
        for (const bool dark : {false, true}) {
            const auto status = icons.get("online", dark, size, false, 0);
            const auto original = tray_pixels(status, size);
            expect(!original.empty(), "read status pixels");
            for (const UINT edge : {ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM}) {
                const auto initial = tray_pixels(icons.get("online", dark, size, true, 1, .004, edge), size);
                const auto hidden = tray_pixels(icons.get("online", dark, size, true, 1, .005, edge), size);
                const auto half = tray_pixels(icons.get("online", dark, size, true, 1, .34, edge), size);
                const auto end = icons.get("online", dark, size, true, 2, 1, edge);
                const auto final = tray_pixels(end, size);
                expect(points_to(final, size, edge, dark), "chevron points to taskbar with contrast");
                const auto weight = [](const auto& pixels) {
                    unsigned sum = 0;
                    for (const auto p : pixels) sum += p >> 24;
                    return sum;
                };
                expect(initial == original && !hidden.empty() && !weight(hidden), "single handoff to moving glyph");
                expect(std::abs(2. * weight(half) - weight(final)) < weight(final) * .05,
                       "chevron is half opaque at .34 progress");
                expect(!half.empty() && half != original && half != final, "intermediate tray transition");
                expect(icons.get("busy", dark, size, true, 3, 1, edge) == end && !icons.interval_ms(),
                       "fully collapsed arrow hides busy animation and is reused");
                expect(tray_pixels(icons.get("online", dark, size, false, 4, .34, edge), size) == half,
                       "reversing the same progress preserves pixels");
                expect(icons.get("online", dark, size, false, 5) == status && !icons.interval_ms(),
                       "detach restores cached status");
            }
        }
    }
    icons.get("busy", true, 48, true, 6);
    const auto crest = tray_pixels(icons.get("busy", true, 48, true, 6.35), 48);
    const auto sampled = icons.mark().wave;
    icons.get("busy", true, 48, true, 6.40, .005);
    icons.get("busy", true, 48, true, 7.0, 1);
    expect(icons.mark().wave == sampled && !icons.interval_ms(), "detached wave is frozen for flight");
    expect(tray_pixels(icons.get("busy", true, 48, true, 20), 48) == crest,
           "closing at the same phase restores the exact busy glyph");
    const auto users = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    const auto gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
    for (int i = 0; i < 100; ++i)
        icons.get("online", true, 48, false, i, ((i % 10) + 1) / 10.0, static_cast<UINT>(i % 4));
    expect(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS) <= users + 1 &&
           GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdi + 2,
           "repeated chevron frames retain one icon and release temporary bitmaps");
    icons.clear();
    icons.clear();
    expect(!icons.interval_ms(), "collapse state cleared");
}

void collapse_shell() {
    shell = {};
    shell.window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    expect(shell.window != nullptr, "message-only tray transition host");
    if (!shell.window) return;
    shell.online = true;
    Tray tray({fake_notify, fake_rect});
    tray.add(shell.window, nullptr);
    tray.update("online", false, L"Online");
    const auto normal = shell.current;
    const auto count = shell.modifications;
    tray.set_collapse(0, ABE_LEFT);
    tray.set_collapse(.3, ABE_LEFT, true);
    expect(shell.modifications == count && shell.current == normal, "detached and reduced first half are static");
    RECT anchor{};
    expect(tray.icon_rect(anchor), "opening has a live anchor");
    const int sampled = shell.bounds_queries;
    tray.set_collapse(.8, ABE_LEFT, true);
    expect(shell.bounds_queries == sampled, "first icon frame reuses the anchor visibility check");
    const auto arrow = shell.current;
    const auto open = shell.modifications;
    const auto action = win::widen(copy::text("tray.collapse"));
    expect(copy::contains("tray.collapse") && !action.empty() && arrow && arrow != normal && shell.tip == L"Online，" + action,
           "attached tooltip carries status and collapse action");
    tray.set_collapse(1, ABE_LEFT);
    tray.update("busy", false, L"Online");
    for (int i = 0; i < 8; ++i) tray.tick();
    expect(shell.current == arrow && shell.modifications == open, "no background polling when arrow is steady");
    tray.update("busy", false, std::wstring(160, L'a'), true);
    expect(shell.tip.size() < 128 && shell.tip.ends_with(action), "retain accessible action on truncated tooltip");
    tray.set_collapse(1, ABE_RIGHT);
    expect(shell.current && shell.current != arrow, "taskbar relocation refreshes chevron");
    tray.set_collapse(0, ABE_RIGHT);
    expect(!shell.tip.ends_with(action) && shell.current != normal, "close restores latest status");
    tray.update("online", false, L"Online", true);
    tray.set_collapse(1, ABE_TOP);
    shell.icons = 0;
    tray.add(shell.window, nullptr);
    expect(tray.ready() && shell.icons == 1 && shell.tip.ends_with(action), "shell restart retains open panel");
    shell.accept = false;
    tray.set_collapse(0, ABE_TOP);
    expect(!tray.ready() && shell.icons == 0, "failed close starts registration retry");
    const auto attempts = shell.attempts;
    tray.set_collapse(1, ABE_BOTTOM);
    tray.set_collapse(.1, ABE_BOTTOM);
    tray.set_collapse(1, ABE_BOTTOM);
    expect(shell.attempts == attempts, "transition frames do not flood unavailable shell");
    shell.accept = true;
    tray.tick();
    expect(tray.ready() && shell.icons == 1 && shell.tip.ends_with(action), "registration retries latest direction");
    tray.set_collapse(std::numeric_limits<double>::quiet_NaN(), ABE_BOTTOM);
    expect(shell.tip == L"Online", "invalid progress resets status");
    tray.remove();
    tray.set_collapse(1, ABE_BOTTOM);
    tray.tick();
    expect(!tray.ready() && !shell.icons, "late transition cannot resurrect removed icon");
    DestroyWindow(shell.window);
    shell.window = nullptr;
}
