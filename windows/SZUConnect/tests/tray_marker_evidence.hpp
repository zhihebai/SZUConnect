#pragma once

#include <algorithm>
#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace marker_evidence {

void match_tray_icon(View& view, TrayPopup& popup, const motion::TrayLayout& layout, const char* state, bool dark,
                              HICON captured = nullptr) {
    const int size = GetSystemMetricsForDpi(SM_CXSMICON, 192);
    TrayGlyphs icons;
    const auto icon = captured ? captured : icons.get(state, dark, size, false, 0);
    require(icon != nullptr, "create actual tray icon for first frame");
    ComPtr<IWICBitmap> original;
    checked(view.imaging->CreateBitmapFromHICON(icon, &original), "read actual tray icon");
    const UINT stride = size * 4, bytes = size * stride;
    std::vector<BYTE> bgra(bytes);
    checked(original->CopyPixels(nullptr, stride, bytes, bgra.data()), "read tray icon pixels");
    const auto offset = popup.origin_for_testing();
    const auto first = marker_pixels(popup, {}, view);
    const int left = int(layout.origin.x - offset.x) - size / 2;
    const int top = int(layout.origin.y - offset.y) - size / 2;
    require(left >= 0 && top >= 0 && left + size <= int(first.width) && top + size <= int(first.height),
            "original icon inside the compositing layer");
    int coverage = 0, error = 0, color_error = 0, solid = 0;
    for (int y = 0; y < size; ++y) for (int x = 0; x < size; ++x) {
        const auto i = y * stride + 4 * x;
        const int a = bgra[i + 3];
        coverage += a;
        error += std::abs(first.alpha(left + x, top + y) - a);
        // HICON and WIC can disagree about premultiplication on translucent edges.
        if (a < 250 || first.alpha(left + x, top + y) < 250) continue;
        ++solid;
        const auto j = ((top + y) * first.width + left + x) * 4;
        for (UINT c = 0; c < 3; ++c)
            color_error = std::max(color_error, std::abs(first.bgra[j + c] - bgra[i + c]));
    }
    require(coverage > 0 && error * 20 < coverage, "first frame must preserve the original tray icon pixels");
    require(solid > 0 && color_error <= 6, "first frame preserves the actual shell icon color");
}

void marks(View& view, const motion::TrayLayout& layout, bool dark, const char* side) {
    const auto saved = stage;
    for (const auto* state : {"online", "busy", "attention", "disconnected", "idle"}) {
        stage = std::string("tray glyph ") + side + " " + state;
        auto scene = view.host.scene;
        auto& line = *scene.signal_input;
        const bool busy = std::string_view(state) == "busy";
        const auto position = std::string_view(state) == "online" ? motion::Position::connected :
                              std::string_view(state) == "disconnected" ? motion::Position::disconnected :
                              std::string_view(state) == "idle" ? motion::Position::uncertain :
                              busy ? motion::Position::campus : motion::Position::network;
        line.position = position;
        line.busy = busy;
        line.tone = position == motion::Position::connected ? motion::Tone::normal : motion::Tone::warning;
        line.lift = busy ? .34 : position == motion::Position::connected ? 1 : 0;
        TrayGlyphs icons;
        const int pixels = GetSystemMetricsForDpi(SM_CXSMICON, 192);
        auto icon = icons.get(state, dark, pixels, busy, 1.);
        if (busy) icon = icons.get(state, dark, pixels, true, 1.24);
        const auto mark = icons.mark();
        TrayPopup popup;
        require(icon && popup.prepare(view.host.window, layout, scene, make_palette(dark, false), mark,
                                      dark, 192, 1, 0) && popup.has_relay_for_testing(), "native icon measurement");
        match_tray_icon(view, popup, layout, state, dark, icon);
        const auto origin = popup.origin_for_testing();
        const auto first = marker_pixels(popup, {}, view);
        motion::TrayTransition early;
        early.aim(true, 0);
        early.step(.009);
        const auto faint = early.progress();
        require(faint.expand > 0 && faint.expand < .005 && faint.opacity > 0 &&
                marker_pixels(popup, faint, view).bgra == first.bgra,
                "the resting shell icon stays exact through subpixel panel alpha");
        require(marker_pixels(popup, {.005, 0, 0}, view).bgra != first.bgra,
                "the projected line and socket depart as the shell yields the glyph");
        require(marker_pixels(popup, {.004, .25, 0}, view).bgra != first.bgra,
                "an early reversal with visible material cannot reuse the resting icon");
        motion::TrayTransition close;
        close.aim(true, 1, true);
        close.aim(false, 1);
        for (int ms : {0, 65, 100, 130, 210, 285, 330, 360, 375, 389, 390}) {
            close.step(1 + ms / 1000.);
            auto progress = close.progress();
            progress.opacity = progress.content_opacity = 0;
            const auto frame = popup.flight_for_testing(progress);
            const auto image = marker_pixels(popup, progress, view);
            const auto x = [&](design::Pt pt) { return int(std::floor(2 * pt.x - origin.x)); };
            const auto y = [&](design::Pt pt) { return int(std::floor(2 * pt.y - origin.y)); };
            const auto covered = [&](design::Pt p) {
                for (int i = x(p) - 2; i <= x(p) + 2; ++i)
                    for (int j = y(p) - 2; j <= y(p) + 2; ++j)
                        if (image.alpha(i, j) >= 48) return true;
                return false;
            };
            require(!frame.strand.empty() && covered(frame.strand.front()) && covered(frame.strand.back()) &&
                    covered(frame.strand[frame.strand.size() / 2]), "both ends and middle of the single stroke remain visible");
            const int alpha = image.alpha(x(frame.socket), y(frame.socket));
            if (ms == 0 || ms >= 285) {
                const bool filled = ms == 0 ? position == motion::Position::connected : mark.solid();
                require(filled ? alpha > 225 : alpha < 24, "socket matches the respective target and source fill");
                const auto rim = design::Pt{frame.socket.x, frame.socket.y - frame.socket_radius};
                require(covered(rim), "outer socket remains painted");
            }
            if (ms == 390) require(first.bgra == image.bgra, "closing returns exactly to the source icon");
            if (layout.edge == motion::TrayEdge::bottom && !view.output.empty() && (ms == 100 || ms == 375)) {
                ComPtr<IWICBitmap> bitmap;
                require(popup.frame_for_testing(progress, view.imaging, &bitmap), "record isolated stroke");
                const auto name = std::string("tray-mark-") + state + "-" + std::to_string(ms) + ".png";
                write_png(view.imaging, bitmap.Get(), view.output / name, true);
            }
        }
    }
    stage = saved;
}

}  // namespace marker_evidence
