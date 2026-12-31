#pragma once

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct TrayPixel {
    int r, g, b, a;
    int difference(TrayPixel other) const {
        return std::max({std::abs(r - other.r), std::abs(g - other.g), std::abs(b - other.b), std::abs(a - other.a)});
    }
};
struct MarkerPixels {
    UINT width{}, height{};
    std::vector<BYTE> bgra;
    int alpha(int x, int y) const {
        if (x < 0 || y < 0 || x >= int(width) || y >= int(height)) return 0;
        return bgra[(static_cast<std::size_t>(y) * width + x) * 4 + 3];
    }
};

MarkerPixels marker_pixels(TrayPopup& popup, motion::TrayProgress progress, View& view) {
    ComPtr<IWICBitmap> bitmap;
    require(popup.frame_for_testing(progress, view.imaging, &bitmap), "render native marker frame");
    MarkerPixels result;
    checked(bitmap->GetSize(&result.width, &result.height), "marker frame dimensions");
    const auto stride = 4 * result.width, size = stride * result.height;
    result.bgra.resize(size);
    checked(bitmap->CopyPixels(nullptr, stride, size, result.bgra.data()), "read marker alpha");
    ++frames;
    return result;
}

#include "tray_marker_evidence.hpp"

void tall_popup_frames(View& view, int height, int open, int close, int turn) {
    const auto previous = stage;
    const bool history = view.ui.page == Page::records;
    const auto prefix = std::string(history ? "tray-tall-history-" : "tray-tall-details-") + std::to_string(height) + "-";
    const bool dark = history;
    const auto text = history ? 1.5f : 1.f;
    const auto hwnd = view.host.window;
    constexpr UINT position = SWP_NOACTIVATE | SWP_NOZORDER;
    require(view.ui.anchored, "attached expanded fixture");
    const auto width = view.host.scene.signal_input->width;
    const int w = static_cast<int>(std::lround(width * 2));
    require(SetWindowPos(hwnd, nullptr, 0, 0, w, height, position), "tall popup client size");
    const auto previous_height = std::max(view.host.scene.layers.front().viewport.bottom, view.host.scene.compact_footer_bottom);
    view.layout(static_cast<float>(width), height * .5f);
    const auto layout = motion::tray_at_panel({width, height + 24.}, motion::TrayEdge::bottom,
                                               {0, 0, double(w), double(height)}, 192, true);
    const auto palette = make_palette(dark, false);
    TrayPopup popup;
    const design::TrayMark mark{design::Mark::ok};
    require(popup.prepare(hwnd, layout, view.host.scene, palette, mark, dark, 192, text, 0) &&
            popup.has_relay_for_testing(), "tall scene relays the signal");
    const auto offset = popup.origin_for_testing();
    const auto label = view.host.scene.visible_rect(view.widget("home.autoLogin"));
    const auto reference = marker_pixels(popup, {1, 1, 1}, view);
    // Use the actual text ink in the settled frame. Exclude the switch on the left.
    std::vector<motion::Point> letters;
    const int paper = int((dark ? design::kDark : design::kLight).flyout >> 24);
    for (int y = int(label.top * 2); y < label.bottom * 2; ++y) {
        for (int x = int((label.left + 48) * 2); x < label.right * 2; ++x) {
            const auto i = std::size_t(y - offset.y) * reference.width + std::size_t(x - offset.x);
            if (std::abs(reference.bgra.at(i * 4 + 2) - paper) > 85) letters.push_back({x + .5, y + .5});
        }
    }
    require(letters.size() > 100, "visible auto-login label ink");
    const auto signal = view.host.scene.visible_rect(view.widget("home.signal"));
    std::vector<motion::Point> body;
    for (const auto& item : view.host.scene.widgets) {
        if (item.text.empty() || (item.kind != Kind::text && item.kind != Kind::button)) continue;
        const auto box = view.host.scene.visible_rect(item);
        if (box.top < signal.top + 24 || box.bottom > label.top || box.top > signal.bottom + 100) continue;
        for (int y = int(box.top * 2); y < box.bottom * 2; ++y) {
            for (int x = int(box.left * 2); x < box.right * 2; ++x) {
                const auto i = std::size_t(y - offset.y) * reference.width + std::size_t(x - offset.x);
                if (std::abs(reference.bgra.at(i * 4 + 2) - paper) > 48) body.push_back({x + .5, y + .5});
            }
        }
    }
    require(body.size() > 60, "the expanded panel contains visible text below the signal");
    int guarded_pixels = 0;
    const auto inspect = [&](motion::TrayProgress progress, const char* phase, int ms, bool save) {
        stage = prefix + phase + "-" + std::to_string(ms);
        if (save && !view.output.empty()) {
            ComPtr<IWICBitmap> image;
            require(popup.frame_for_testing(progress, view.imaging, &image), "render tall popup");
            write_png(view.imaging, image.Get(), view.output / (stage + ".png"), true);
            ++frames;
        }
        const auto pose = motion::tray_pose(layout, progress);
        const auto frame = marker_pixels(popup, progress, view);
        if (progress.pose().text() > .03 && progress.expand < .74) {
            auto bare = progress;
            bare.content_opacity = 0;
            const auto backdrop = marker_pixels(popup, bare, view);
            bare.opacity = 0;
            const auto stroke = marker_pixels(popup, bare, view);
            for (const auto letter : body) {
                const auto x = int(pose.clip.left + letter.x * pose.scale - offset.x);
                const auto y = int(pose.clip.top + letter.y * pose.scale - offset.y);
                if (stroke.alpha(x, y) < 64) continue;
                ++guarded_pixels;
                const auto i = (std::size_t(y) * frame.width + x) * 4;
                for (int c = 0; c < 3; ++c)
                    require(std::abs(frame.bgra.at(i + c) - backdrop.bgra.at(i + c)) <= 4,
                            "moving strand masks the intersected text on the expanded panel");
            }
        }
        progress.opacity = progress.content_opacity = 0;
        const auto ink = marker_pixels(popup, progress, view);
        // Compare letter pixels to the empty gap between the switch and its caption.
        // Omit any positions covered by the moving stroke from the contrast estimate.
        const int paper_x = int(pose.clip.left + (label.left + 44) * 2 * pose.scale - offset.x);
        const auto red = [&](int x, int y) { return frame.bgra.at((std::size_t(y) * frame.width + x) * 4 + 2); };
        int hits = 0, contrast = 0;
        for (const auto letter : letters) {
            const int x = int(pose.clip.left + letter.x * pose.scale - offset.x);
            const int y = int(pose.clip.top + letter.y * pose.scale - offset.y);
            if (ink.alpha(x, y) >= 96) ++hits;
            if (ink.alpha(x, y) < 4 && ink.alpha(paper_x, y) < 4)
                contrast = std::max(contrast, std::abs(red(x, y) - red(paper_x, y)));
        }
        require(!hits || contrast <= 10, "moving stroke covers auto-login text at " +
                std::to_string(hits) + " glyph pixels, contrast " + std::to_string(contrast));
        if (progress.expand >= .95) require(contrast > 80, "expanded panel displays auto-login text");
    };
    motion::TrayTransition travel;
    travel.aim(true, 0);
    for (int ms : {110, 113, 116, 119, 122, 125, 128, 131, open, open + 7, 165, 180, 195, 210, 590}) {
        travel.step(ms / 1000.);
        inspect(travel.progress(), "open", ms, ms == open || ms == 195);
    }
    travel.aim(false, .59);
    for (int ms : {86, 93, 98, 104, 110, 135, close - 10, close}) {
        travel.step(.59 + ms / 1000.);
        inspect(travel.progress(), "close", ms, ms == close);
    }
    travel.aim(true, 1.);
    travel.aim(false, 1.157);
    travel.step(1.157 + turn / 1000.);
    inspect(travel.progress(), "reverse", turn, true);
    travel.aim(true, 1.157 + turn / 1000.);
    for (int ms : {10, 25, 55, 95}) {
        travel.step(1.157 + (turn + ms) / 1000.);
        inspect(travel.progress(), "reopen", ms, false);
    }
    require(guarded_pixels > 0, "expanded motion really crosses an underlying text row");
    travel.aim(true, 2, true);
    require(!travel.live() && marker_pixels(popup, travel.progress(), view).bgra == reference.bgra,
            "reduced motion shows the entire original frame without a text mask");
    popup.reset();
    require(SetWindowPos(hwnd, nullptr, 0, 0, 1400, 1600, position), "restore tall fixture");
    view.layout(static_cast<float>(width), previous_height);
    stage = previous;
}

void popup_frames(View& view, bool online, bool dark) {
    const auto previous_stage = stage;
    constexpr float dpi = 192;
    const auto bottom_dip = std::max(view.host.scene.layers.front().viewport.bottom, view.host.scene.compact_footer_bottom);
    const auto height = static_cast<int>(std::ceil(bottom_dip * 2));
    const auto width = static_cast<int>(std::ceil(view.host.scene.signal_input->width * 2));
    const auto window = view.host.window;
    require(height >= 240 && height < 1300, "measured popup height");
    require(SetWindowPos(window, nullptr, 0, 0, width, height, SWP_NOACTIVATE | SWP_NOZORDER), "fixture client size");
    const motion::Bounds panel{0, 0, double(width), double(height)};
    const design::TrayMark mark{online ? design::Mark::ok : design::Mark::cut};
    const auto palette = make_palette(dark, false);
    const auto mode = online ? (dark ? "dark" : "light") : "offline";
    const auto signal = view.host.scene.visible_rect(view.widget("home.signal"));
    const auto paper_end = motion::Point{(signal.right - 26.) * 2, (signal.top + 20.) * 2};
    std::unique_ptr<std::FILE, decltype(&std::fclose)> csv(nullptr, &std::fclose);
    if (!view.output.empty()) {
        std::FILE* file = nullptr;
        const auto path = view.output / "tray-evidence.csv";
        const bool first = online && !dark;
        require(!_wfopen_s(&file, path.c_str(), first ? L"wbx" : L"ab") && file, "open tray evidence");
        csv.reset(file);
        if (first) std::fputs("mode,edge,phase,ms,expand,alpha,text,scale,travel,ink,settle,x,y,red,green,blue,alpha_center,png\n", file);
    }
    TrayPopup popup;
    for (auto edge : {motion::TrayEdge::bottom, motion::TrayEdge::left, motion::TrayEdge::top, motion::TrayEdge::right}) {
        const bool side = edge == motion::TrayEdge::left || edge == motion::TrayEdge::right;
        const motion::Point anchor{side ? (edge == motion::TrayEdge::left ? -48. : width + 48.) : double(width / 2),
            side ? double(height / 2) : (edge == motion::TrayEdge::top ? -48. : height + 48.)};
        const auto layout = motion::tray_at_panel(anchor, edge, panel, dpi, true,
                                                  {-24, -24, width + 48., height + 48.});
        const auto prepare = [&] {
            return popup.prepare(window, layout, view.host.scene, palette, mark, dark, dpi, 1, 0);
        };
        require(prepare() && popup.matches(window, layout, view.host.scene) && popup.has_relay_for_testing(), "endpoint relay geometry");
        if (edge == motion::TrayEdge::bottom) {
            if (online) {
                // Windows can use a dark taskbar beneath a light application, or vice versa.
                TrayPopup mixed;
                require(mixed.prepare(window, layout, view.host.scene, palette, mark, !dark, dpi, 1, 0),
                        "opposite shell and application themes");
                marker_evidence::match_tray_icon(view, mixed, layout, "online", !dark);
                const auto offset = mixed.origin_for_testing();
                const auto check_ink = [&](motion::TrayProgress progress, bool light_ink) {
                    const auto f = mixed.flight_for_testing(progress);
                    const auto pixels = marker_pixels(mixed, progress, view);
                    const auto visible = [&](design::Pt point) {
                        const int cx = int(std::floor(point.x * 2 - offset.x));
                        const int cy = int(std::floor(point.y * 2 - offset.y));
                        for (int y = cy - 1; y <= cy + 1; ++y) for (int x = cx - 1; x <= cx + 1; ++x) {
                            if (pixels.alpha(x, y) < 210) continue;
                            const auto red = pixels.bgra.at((std::size_t(y) * pixels.width + x) * 4 + 2);
                            if (light_ink ? red > 175 : red < 90) return true;
                        }
                        return false;
                    };
                    require(visible(f.socket) && visible(f.strand.at(f.strand.size() / 2)),
                            "both the line and dot contrast with the surface beneath them");
                };
                check_ink({.007, 0, 0}, !dark);
                check_ink({.32, 1, 0}, dark);
                check_ink({.007, 0, 0}, !dark);
                require(marker_pixels(mixed, {.004, 0, 0}, view).bgra == marker_pixels(mixed, {}, view).bgra,
                        "shell and projected icon coincide as the tray restores its own pixels");
            }
            auto& scene = view.host.scene;
            const auto title = std::find_if(scene.widgets.begin(), scene.widgets.end(),
                [](const Widget& w) { return w.id == "status.headline"; });
            require(title != scene.widgets.end(), "refresh fixture headline");
            const motion::TrayProgress pose{.9, 1, 1};
            const auto original = marker_pixels(popup, pose, view);
            const auto refresh = [&] { return popup.refresh(window, layout, scene, palette, dark, dpi, 1, 0, pose); };
            const auto label = title->text;
            title->text = L"Offline fixture";
            require(refresh() && popup.matches(window, layout, scene) &&
                    marker_pixels(popup, pose, view).bgra != original.bgra, "refresh visible headline without showing a window");
            title->text = label;
            for (bool secret : {true, false}) {
                Widget denied;
                denied.kind = secret ? Kind::text : Kind::field;
                denied.secret = secret;
                scene.widgets.push_back(denied);
                require(!refresh() && !popup.matches(window, layout, scene), "never refresh from forms or secrets");
                scene.widgets.pop_back();
            }
            require(refresh() && marker_pixels(popup, pose, view).bgra == original.bgra,
                    "refreshed frame restores the original image at the same progress");
        }
        auto& sample_widget = view.host.scene.widgets.front();
        const auto saved = sample_widget.text;
        sample_widget.text = L"offline-fixture-change";
        require(!popup.matches(window, layout, view.host.scene), "a same-size label change invalidates the cached frame");
        sample_widget.text = saved;
        auto& lift = view.host.scene.signal_input->lift;
        const auto saved_lift = lift;
        lift = lift == 1. ? .5 : 1.;
        require(!popup.matches(window, layout, view.host.scene), "a different line height invalidates the cached frame");
        lift = saved_lift;
        require(popup.matches(window, layout, view.host.scene), "unchanged content can reverse using the cached frame");
        const auto origin = popup.origin_for_testing();
        const auto start = motion::Point{anchor.x + (mark.dot_x - 8) * 2, anchor.y + (mark.y() - 8) * 2};
        const auto edge_name = side ? (edge == motion::TrayEdge::left ? "left" : "right") :
                                      (edge == motion::TrayEdge::top ? "top" : "bottom");
        const auto frame = [&](motion::TrayProgress progress, const char* phase, int ms, const std::string& label = {}) {
            stage = std::string("tray ") + mode + " " + edge_name + " " + phase + " " + std::to_string(ms) + "ms";
            const auto p = progress.pose();
            const auto f = popup.flight_for_testing(progress);
            const auto pose = motion::tray_pose(layout, progress);
            const motion::Point target{pose.clip.left + paper_end.x * pose.scale, pose.clip.top + paper_end.y * pose.scale};
            const auto u = p.travel();
            const double x = start.x + (target.x - start.x) * u * (.52 + .48 * u);
            const double y = start.y + (target.y - start.y) * u * (1.38 - .38 * u);
            require(std::hypot(x - f.socket.x * 2, y - f.socket.y * 2) < 1e-6 && f.scale == pose.scale,
                    "taskbar point moves to the exact projected panel end");
            if (p.extent >= .78) require(std::hypot(x - target.x, y - target.y) < 1e-6,
                                         "socket joins the panel at 78 percent");
            const auto image = marker_pixels(popup, progress, view);
            const auto ix = int(std::floor(x - origin.x)), iy = int(std::floor(y - origin.y));
            require(ix >= 14 && iy >= 14 && ix + 14 < int(image.width) && iy + 14 < int(image.height),
                    "endpoint fits the layered image");
            const auto pixel = [&](int i, int j) {
                const auto q = (std::size_t(j) * image.width + i) * 4;
                return TrayPixel{image.bgra[q + 2], image.bgra[q + 1], image.bgra[q], image.bgra[q + 3]};
            };
            const auto c = pixel(ix, iy);
            if (p.extent >= .85 && p.opacity >= .9) {
                const auto paper = pixel(ix + 14, iy);
                const bool filled = view.host.scene.signal_input->position == motion::Position::connected;
                require(filled ? c.g > c.r + 40 && c.g > c.b + 40 : c.difference(paper) <= 12,
                        "settled socket uses solid green or an open center");
                int top = iy, bottom = iy, right = ix;
                for (int d = 1; d <= 13; ++d) {
                    if (pixel(ix, iy - d).difference(paper) > 30) top = iy - d;
                    if (pixel(ix, iy + d).difference(paper) > 30) bottom = iy + d;
                    if (pixel(ix + d, iy).difference(paper) > 30) right = ix + d;
                }
                const auto radius = .5 * (bottom - top + 1);
                require(std::abs(radius - 9.9 * f.scale) <= 1.2 &&
                        std::abs((bottom + top + 1) * .5 - (y - origin.y)) < 1.2 &&
                        std::abs(right + 1 - radius - (x - origin.x)) < 1.7,
                        "the measured circle and radius follow the projected endpoint");
            }
            if (csv) {
                const auto name = label.empty() ? std::string{} : std::string("tray-") + mode + "-" + label + ".png";
                if (!name.empty()) {
                    ComPtr<IWICBitmap> output;
                    require(popup.frame_for_testing(progress, view.imaging, &output), "record native motion");
                    write_png(view.imaging, output.Get(), view.output / name, true);
                }
                std::fprintf(csv.get(), "%s,%s,%s,%d,%.9f,%.9f,%.9f,%.9f,%.9f,%.9f,%.9f,%.5f,%.5f,%d,%d,%d,%d,%s\n",
                    mode, edge_name, phase, ms, p.extent, p.opacity, p.text(), p.scale(), u, p.ink(), p.settle(),
                    x - origin.x, y - origin.y, c.r, c.g, c.b, c.a, name.c_str());
            }
            return image.bgra;
        };
        motion::TrayTransition travel;
        marker_evidence::match_tray_icon(view, popup, layout, online ? "online" : "attention", dark);
        if (online && !dark) marker_evidence::marks(view, layout, dark, edge_name);
        const auto initial = frame(travel.progress(), "open", 0);
        travel.aim(true, 0);
        const bool bottom = edge == motion::TrayEdge::bottom;
        for (int ms : {50, 65, 85, 95, 130, 160, 190, 195, 245, 260, 310, 360, 460, 590}) {
            travel.step(ms / 1000.);
            const bool show = bottom && (ms == 65 || ms == 130 || ms == 195 || ms == 260 ||
                                         ms == 360 || ms == 460 || ms == 590);
            const auto image = frame(travel.progress(), "open", ms, show ? "open-" + std::to_string(ms) :
                                     ms == 130 ? std::string(edge_name) + "-open-130" : std::string{});
            if (ms <= 95) {
                auto empty = travel.progress();
                empty.content_opacity = 0;
                require(image == marker_pixels(popup, empty, view).bgra, "no text behind the travelling stroke");
            }
        }
        const POINT halfway{width / 2, height / 2};
        require(!popup.project_hit(halfway, {.899, 1, 1}) && popup.project_hit(halfway, {.9, 1, 1}),
                "the moving surface accepts projected input from 90 percent onward");
        travel.aim(false, .6);
        for (int ms : {16, 50, 65, 100, 130, 170, 195, 240, 290, 340, 389, 390}) {
            travel.step(.60 + ms / 1000.);
            const bool save = bottom && online && !dark && (ms == 65 || ms == 130 || ms == 195 || ms == 290 || ms == 340);
            const auto closed = frame(travel.progress(), "close", ms, save ? "close-" + std::to_string(ms) : std::string{});
            if (ms == 390) require(initial == closed, "final frame returns exactly to the taskbar icon");
        }
        require(!travel.live(), "finished closing at 390 ms");
        travel.aim(true, 1.);
        travel.step(1.13);
        const auto opening = frame(travel.progress(), "reverse", 130);
        travel.aim(false, 1.13);
        require(opening == frame(travel.progress(), "turn-close", 130), "no pixel changes on first reversal");
        for (int ms : {17, 33, 50, 83, 133, 200}) {
            travel.step(1.13 + ms / 1000.);
            frame(travel.progress(), "reverse", ms, bottom && !dark ? "reverse-" + std::to_string(ms) : std::string{});
        }
        const auto closing = frame(travel.progress(), "before-open", 330);
        travel.aim(true, 1.33);
        require(closing == frame(travel.progress(), "turn-open", 330), "no pixel changes on second reversal");
        travel.step(1.94);
        require(!travel.live() && travel.progress().expand == 1, "reversed panel settles");
        popup.reset();
        require(!popup.ready() && !popup.matches(window, layout, view.host.scene), "tray surface released");
        for (bool secret : {true, false}) {
            Widget denied;
            denied.kind = secret ? Kind::text : Kind::field;
            denied.secret = secret;
            view.host.scene.widgets.push_back(denied);
            require(!prepare() && !popup.ready(), "forms and secrets excluded from transition");
            view.host.scene.widgets.pop_back();
        }
    }
    if (csv) require(std::fflush(csv.get()) == 0 && !std::ferror(csv.get()), "flush tray evidence");
    require(SetWindowPos(window, nullptr, 0, 0, 1400, 1600, SWP_NOACTIVATE | SWP_NOZORDER), "restore client size");
    stage = previous_stage;
}
