#include "canvas.hpp"
#include "scene.hpp"
#include "theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

namespace {
using namespace szu::app;
using Microsoft::WRL::ComPtr;

int checks = 0, failures = 0;

void check(bool ok, const char* label) {
    ++checks;
    if (!ok) {
        if (failures < 20) std::printf("FAIL %s\n", label);
        ++failures;
    }
}

void check_disclosure_motion(int hz) {
    WidgetMotion motion;
    const auto layout = [&](double now, bool open) {
        const double extra = open ? 480 : 0;
        motion.place("card.help", 0, 96 + extra);
        motion.place("question", 0, 48);
        if (open) motion.place("answer", 48, 48 + extra);
        motion.place("next", 48 + extra, 96 + extra);
        motion.place("heading.more", 116 + extra, 136 + extra);
        motion.place("card.more", 143 + extra, 191 + extra);
        motion.settle(now, true, true);
    };
    const auto sample = [&](const char* key, bool card = false) {
        WidgetLook look;
        motion.follow(key, look, card);
        return look;
    };
    layout(0, false);
    layout(1, true);
    float last = 48;
    for (int frame = 0; frame <= hz / 2; ++frame) {
        const auto t = double(frame) / hz;
        motion.begin(1 + t, true);
        // Controller notifications can rebuild a page without changing its geometry.
        layout(1 + t, true);
        const auto body = sample("answer"), row = sample("next");
        const auto card = sample("card.help", true), title = sample("heading.more");
        const float edge = 528 + row.dy;
        check(edge >= last && edge <= 528 && std::abs(edge - std::min(528.f, body.clip_bottom)) < .02f,
              "a tall answer cannot overprint the next row");
        check(body.dy == 0 && title.dy == row.dy && card.grow == row.dy &&
              sample("card.more", true).dy == title.dy, "headings, following rows and cards travel together");
        check(body.readable(180) == (edge + .01f >= 180), "an action waits for its complete clickable area");
        check(motion.end() == (t < .340), "same-position refreshes cannot prolong disclosure motion");
        last = edge;
    }
    layout(2, false);
    motion.begin(2.065, true);
    const float current = 48 + sample("next").dy;
    layout(2.065, true);
    check(current > 48 && current < 528 && std::abs(sample("answer").clip_bottom - current) < .01f &&
          std::abs(528 + sample("next").dy - current) < .01f, "reopening tracks the actual closing edge");
    motion.turn_page(2.08, 1, true, 0, 1);
    motion.begin(2.10, false);
    WidgetLook page;
    motion.page(page);
    check(!motion.turning() && page.dx == 0 && page.alpha == 1 && sample("next").dy == 0 && !motion.end(),
          "disabling animation settles rows and releases waiting native edits");
    motion.begin(2.11, true);
    check(sample("next").dy == 0 && !motion.end(), "enabling animation does not replay hidden work");

    float left = 0, right = 0;
    const auto pill = [&](double now, float x) {
        motion.begin(now, true);
        motion.pill(x, 20, left, right);
        return motion.end();
    };
    pill(3, 10);
    pill(4, 210);
    check(pill(4.08, 210) && left == 10 && right > 30 && right < 230, "marker extends only its leading side");
    check(pill(4 + .333 * .38, 210) && std::abs(left - 10) < .01 && std::abs(right - 230) < .01,
          "at 38 percent the marker covers both selected tabs");
    const auto l = left, r = right;
    check(pill(4 + .333 * .38, 110) && left == l && right == r, "selecting the middle tab preserves both ends");
    check(pill(4.16, 110) && left > l && right < r && right - left >= 20,
          "a destination already inside the marker needs no extra extension");
    check(!pill(4.5, 110) && left == 110 && right == 130, "the marker returns to its resting width");
    motion.turn_page(5, 1, true, 0, 2);
    motion.begin(5.02, true);
    page = {};
    motion.page(page);
    const auto before = page;
    motion.turn_page(5.02, -1, true, 2, 0);
    page = {};
    motion.page(page);
    check(page.dx < 0 && std::abs(before.dx - page.dx - 36) < .01f &&
          std::abs(page.alpha + before.alpha - 1) < .01f, "a quick return travels only the distance already covered");
    motion.begin(6, true);
    motion.turn_page(6, 1, true, 0, 1);
    motion.turn_page(6, -1, true, 1, 0);
    page = {};
    motion.page(page);
    check(!motion.turning() && page.alpha == 1 && !motion.end(), "same-frame tab reversal needs no hidden frames");

    SignalMotion signal;
    motion::LineInput line;
    line.details = true;
    line.station = 0;
    signal.update(line, true, false, 7);
    line.station = 1;
    signal.update(line, true, false, 8);
    const double dt = 1. / hz;
    signal.step(8 + dt);
    const auto moving = signal.emphasis_for_testing();
    line.station = 2;
    signal.update(line, true, false, 8 + dt);
    check(moving == signal.emphasis_for_testing(), "a third destination preserves the currently painted radii");
    signal.step(8 + dt * 2);
    const auto& weights = signal.emphasis_for_testing();
    check(weights[0] > 0 && weights[1] > 0 && weights[2] > 0 &&
          std::abs(weights[0] + weights[1] + weights[2] - 1) < .0001,
          "the outgoing stations cede their remaining emphasis together");
    signal.step(8.4);
    check(!signal.active() && weights[2] == 1, "the third station settles without extra signal frames");
}

void check_disclosure_clip(Canvas& canvas, IWICImagingFactory* wic) {
    ComPtr<IWICBitmap> bitmap;
    const bool ready = SUCCEEDED(wic->CreateBitmap(96, 64, GUID_WICPixelFormat32bppPBGRA,
                                                     WICBitmapCacheOnLoad, &bitmap)) &&
                       canvas.attach_bitmap(nullptr, 96, bitmap.Get());
    check(ready, "disclosure paint target");
    if (!ready) return;
    Scene scene;
    scene.layers.front().viewport = D2D1::RectF(0, 0, 96, 64);
    scene.layers.front().scroll = 8;
    auto& row = scene.widgets.emplace_back();
    row.rect = D2D1::RectF(8, 20, 88, 60);
    row.fill = "accent";
    row.action = [] {};
    row.focusable = true;
    row.look.dy = 4;
    row.look.clip_bottom = 37;
    check(!scene.hit(40, 19) && scene.focus_order().size() == 1, "a clipped button keeps its Tab position without accepting clicks");
    const auto palette = make_palette(false, false);
    const bool begin = canvas.begin();
    check(begin, "begin clipped card");
    if (!begin) return;
    paint(canvas, palette, scene, {}, 96, 64, 0, palette.background);
    std::array<DWORD, 64> pixels{};
    const WICRect column{40, 0, 1, 64};
    check(canvas.end() && SUCCEEDED(bitmap->CopyPixels(&column, 4, 64 * 4, reinterpret_cast<BYTE*>(pixels.data()))),
          "read clipped disclosure pixels");
    check(pixels[15] == pixels[0] && pixels[16] != pixels[0] && pixels[28] != pixels[0] &&
          pixels[29] == pixels[0], "clip follows the scroll transform and stops at the measured edge");
    row.look.clip_bottom = 64;
    check(scene.hit(40, 19) == &row && scene.hit(40, 55) == &row && !scene.hit(40, 56),
          "the revealed action accepts hits at the painted position only");
}

void check_history_release() {
    auto history = std::make_shared<motion::Timeline>();
    history->gaps = {{1, 0.1, 0.1}, {2, 0.5, 0.5}};
    for (const double width : {300.,680.}) {
        const double a = 6 + .1 * (width - 44), b = 6 + .5 * (width - 44);
        const auto gesture = [&](double down, std::optional<double> move, double up) {
            auto preview = history->hit(down, width);
            if (move) preview = *move >= 0 && *move < width ? history->hit(*move, width) : std::nullopt;
            return released_history_gap(history, history, preview, up >= 0 && up < width, up, width);
        };
        check(gesture(a,{},a) == 1, "warning tap selects the pressed marker");
        check(!gesture(a,{},b), "release alone must not select a second warning");
        check(gesture(a,b,b) == 2, "a move previews the second warning before release");
        check(!gesture(a,b,a), "release cannot silently restore the initial warning");
        check(!gesture(a,b,width+1) && !gesture(a,-5,b), "exiting removes the pending warning");
        check(!gesture(a,b+12.1,b), "a nearby healthy sample is not a warning preview");
    }
    check(!released_history_gap(history, history, 2, true, 80, 300), "release in healthy range");
    check(!released_history_gap(history, history, 2, false, 134, 300), "outside release");
    check(!released_history_gap({}, history, 2, true, 134, 300), "live gesture cannot select history");
    check(!released_history_gap(history, {}, 2, true, 134, 300), "history gesture cannot run live action");
    const auto replaced = std::make_shared<motion::Timeline>(*history);
    check(!released_history_gap(history, replaced, 2, true, 134, 300), "new timeline rejects stale release");
    check(released_history_gap(history, history, 2, true, 145.9, 300) == 2 &&
          !released_history_gap(history, history, 2, true, 146, 300), "strict gap threshold");
    check(!released_history_gap(history, history, 2, true, std::numeric_limits<double>::quiet_NaN(), 300),
          "invalid release coordinate");
}

void check_adjacent_warnings() {
    auto line = std::make_shared<motion::Timeline>();
    for (const double width : {300., 680.}) {
        const auto at = [width](double fraction) { return 6 + fraction * (width - 44); };
        const auto hit = [&](double x) { return line->hit(x, width); };
        line->gaps = {{1, .20, .80}, {2, .81, .81}};
        check(hit(at(.80) - .5) == 1 && hit(at(.80)) == 1, "a short warning cannot take the end of a long incident");
        check(hit(at(.80) + .5) == 1 && hit(at(.81) - .5) == 2, "overlapping targets use the nearest incident edge");
        check(released_history_gap(line, line, hit(at(.80)), true, at(.80) + .5, width) == 1 &&
              !released_history_gap(line, line, hit(at(.80)), true, at(.81), width),
              "the previewed edge remains clickable without selecting the next incident");
        line->gaps = {{1, .19, .19}, {2, .20, .80}};
        check(hit(at(.20)) == 2 && hit(at(.20) + .5) == 2, "an earlier point cannot take the start of an incident");
        line->gaps = {{1, 1199. / 1920, 1199. / 1920}, {2, 1200. / 1920, 1200. / 1920}};
        check(hit(at(1199. / 1920)) == 1 && hit(at(1200. / 1920)) == 2,
              "subpixel neighbors keep their own time coordinates");
        line->gaps = {{9, .5, .5}, {4, .5, .5}};
        check(hit(at(.5)) == 4 && hit(at(.5) - 1) == 4 && hit(at(.5) + 1) == 4,
              "coincident warnings follow the newest-first list, independent of record ID");
    }
}

void check_hit_area(Canvas& canvas, bool history, int dpi) {
    const auto scale = dpi / 96.0f;
    Scene scene;
    auto& layer = scene.layers.front();
    layer.viewport = D2D1::RectF(0, 60, 300, 180);
    Builder b(scene, canvas, 0, 16, 268, 60);
    motion::LineInput input;
    if (history) input.history = std::make_shared<motion::Timeline>();
    auto& line = add_signal_line(b, input);
    constexpr float end = 104.0f;
    check(b.y() == end && line.rect.right == 300 && line.rect.left == 0, "edge to edge line");
    check(scene.contains_widget(line, 0, 60) && scene.contains_widget(line, 299.9f, end - .1f), "line boundary");
    check(!scene.contains_widget(line, 300, 60) && !scene.contains_widget(line, 1, 59.9f) &&
          !scene.contains_widget(line, 0, end), "title, right edge and footer excluded");
    if (!history) line.action = [] {};
    check(scene.hit(100, 65) == (history ? nullptr : &line), "history has no live action");
    const unsigned revision = 7;
    std::optional<unsigned> pressed;
    const auto down = [&] {
        if (scene.hit(100, 80) == &line) pressed = revision;
    };
    const auto up = [&](int x, int y, unsigned current) {
        return released_live_signal(pressed, &current, !history && line.enabled,
            scene.contains_widget(line, x / scale, y / scale));
    };
    const int right = MulDiv(220, dpi, 96), pulled = MulDiv(94, dpi, 96);
    down();
    check(up(right, pulled, revision) == !history && !up(right, pulled, revision),
          "pull and release inside the live line requests exactly one check");
    down();
    check(!up(right, MulDiv(110, dpi, 96), revision) && !up(right, pulled, revision),
          "outside release consumes the gesture without checking");
    down();
    check(!up(right, pulled, revision + 1) && !up(right, pulled, revision),
          "changed revision rejects the gesture even after a later return");
    down();
    line.enabled = false;
    check(!up(right, pulled, revision), "disabled line cancels a pending check");
    check(!scene.hit(100, 65) && scene.contains_widget(line, 100, 65), "inactive line has no action");
    layer.scroll = 18;
    check(!scene.contains_widget(line, 80, 54) && scene.contains_widget(line, 80, 65) &&
          !scene.contains_widget(line, 80, end - 17), "scroll clipping");
    scene.layers.emplace_back();
    check(!scene.contains_widget(line, 80, 65), "modal cannot leak signal input");
}

void check_visibility() {
    using Pause = VisualPause;
    const std::array states{Pause::display, Pause::locked, Pause::sleeping, Pause::detached};
    auto order = states;
    do {
        Pause pause;
        for (const auto reason : states) {
            check(pause.set(reason, true) == (reason == states.front()), "pause only once");
            check(!pause.set(reason, true) && pause.paused(), "repeated pause");
        }
        for (const auto reason : order) {
            check(pause.set(reason, false) == (reason == order.back()), "resume after last blocker");
            check(!pause.set(reason, false) && pause.paused() == (reason != order.back()), "repeated wake");
        }
    } while (std::next_permutation(order.begin(), order.end()));
}

void check_gestures(int hz) {
    SignalMotion signal;
    motion::LineInput input;
    input.position = motion::Position::connected;
    input.tone = motion::Tone::normal;
    input.lift = 1;
    double now = 1;
    const auto update = [&] { return signal.update(input, true, false, now); };
    const auto step = [&] { return signal.step(now += 1.0 / hz); };
    check(!update(), "connected and idle");
    check(!signal.pointer(SignalPointer::drag, 12, 0), "no drag before press");
    check(!signal.pointer(SignalPointer::hover, std::numeric_limits<double>::infinity(), 0), "invalid input");
    check(signal.pointer(SignalPointer::press, 10, 20) && update(), "press schedules");
    for (int i = 0; i < 250; ++i) {
        now += 0.00004;
        signal.pointer(SignalPointer::drag, 10 + i, 33);
        check(update() > 0, "drag keeps pending frame");
    }
    check(step() && signal.line_for_testing().hover.v > 0.4, "pointer updates retain first frame time");
    check(signal.pointer(SignalPointer::release, 260, 33) && update(), "release schedules");
    check(!signal.pointer(SignalPointer::release, 260, 33), "release is consumed once");
    check(signal.line_for_testing().pulse_count() == 1, "one release pulse");
    input.busy = input.probing = true;
    update();
    check(signal.line_for_testing().pulse_count() == 1 && signal.line_for_testing().busy,
          "delayed probe shares the release pulse");
    input.busy = input.probing = false;
    update();
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!signal.active() && !step(), "spring and last frame settle");
    signal.pointer(SignalPointer::press, 45, 20);
    update();
    signal.pointer(SignalPointer::cancel, 45, 23);
    update();
    check(signal.line_for_testing().quiet(), "capture cancellation does not pluck");
    signal.pointer(SignalPointer::press, 45, 20);
    update();
    ++input.attachment;
    update();
    check(!signal.pointer(SignalPointer::release, 45, 23), "old attachment cannot release");
    input.busy = true;
    check(update() && step(), "busy updates");
    check(!signal.update(input, false, false, now) && !step() && !signal.active(), "hide drops pending frame");
    now += 600;
    check(!signal.update(input, true, true, now) && !step(), "reduced motion has no callbacks");
    check(!signal.pointer(SignalPointer::press, 45, 20), "reduced motion has no drag animation");
    check(update() && step(), "motion can resume");
    input.history = std::make_shared<motion::Timeline>();
    update();
    check(!signal.pointer(SignalPointer::press, 45, 20), "history does not pluck");
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!signal.active(), "live busy state does not animate history");
    input.history.reset();
    input.busy = false;
    input.position = motion::Position::network;
    input.lift = .34;
    update();
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!signal.active() && signal.line_for_testing().loose(), "network break settles");
    input.position = motion::Position::connected;
    check(update() && step() && signal.line_for_testing().pulse_count() == 1 &&
          signal.line_for_testing().flare > 0, "one contact when rejoining");
    input.position = motion::Position::campus;
    update();
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!signal.active() && signal.line_for_testing().quiet(), "aborted contact cannot keep a frame clock running");
    input.position = motion::Position::connected;
    input.details = true;
    update();
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!signal.active() && signal.line_for_testing().joined() && signal.line_for_testing().nodes.v == 1 &&
          signal.line_for_testing().middle.v == 1, "detail stations persist after connection settles");
    input.result = 17;
    check(update() && signal.line_for_testing().pulse_count() == 1 && signal.line_for_testing().flare == 0,
          "routine result is a single pluck without a contact halo");
    for (int i = 0; i < hz * 3 && signal.active(); ++i) step();
    check(!update(), "repeated display of the same result stays idle");
    input.station = 0;
    check(update() && step(), "begin station selection");
    signal.suspend();
    now += 90;
    check(!signal.active() && !step() && !update() && signal.emphasis_for_testing()[0] == 1,
          "covered station settles without replay or wakeups");
    input.station = 1;
    check(update() && step() && signal.emphasis_for_testing()[0] > 0 &&
          signal.emphasis_for_testing()[1] > 0 && signal.emphasis_for_testing()[1] < 1,
          "next station animates from the last selection after uncovering");
    signal.suspend();
    ++input.attachment;
    input.station = 2;
    check(!update() && signal.emphasis_for_testing()[2] == 1, "new network starts independently");
    input.busy = true;
    check(update() && step(), "busy after changing networks");
    signal.suspend();
    check(!step() && update() && step() && signal.line_for_testing().sweep.to == 1,
          "resume the live sweep once visible");
    signal.suspend();
    check(!signal.update(input, true, true, now) && !step(), "reduce motion takes priority on resume");
}

void check_sheet_geometry() {
    Scene scene;
    auto& layer = scene.layers.emplace_back();
    layer.frame = {20, 40, 380, 340};
    layer.viewport = {21, 40, 379, 258};
    auto& action = scene.widgets.emplace_back();
    action.kind = Kind::button;
    action.layer = 1;
    action.scrolls = false;
    action.rect = {210, 282, 360, 314};
    action.action = [] {};
    scene.dialog_in = .1f;
    check(!scene.hit(290, 300), "no activation through an invisible sheet");
    scene.dialog_in = .5f;
    const auto center = scene.sheet_center();
    const auto painted = scene.sheet_bounds(action.rect);
    check(center.x == 200 && center.y == 190 && painted.right > 363 && painted.bottom > 317,
          "sheet transform includes the footer");
    check(scene.hit(362, 316) == &action && !scene.hit(260, 283), "sheet hit follows the rendered buttons");
    scene.dialog_in = 1;
    check(!scene.hit(362, 316) && scene.hit(260, 283) == &action, "sheet returns to fixed bounds");
    action.scrolls = true;
    action.rect = {210, 245, 360, 283};
    scene.dialog_in = .5f;
    check(scene.hit(362, 258) == &action && !scene.hit(362, 262), "sheet clips scrolling content before transform");
}

double contrast_on_glass(DWORD pbgra, bool bright, D2D1_COLOR_F ink) {
    const auto linear = [](double c) {
        return c <= .04045 ? c / 12.92 : std::pow((c + .055) / 1.055, 2.4);
    };
    const double white = bright ? 1. - (pbgra >> 24) / 255. : 0.;
    const auto y = [&](double alpha) {
        const auto channel = [&](int shift, double pigment) {
            const double paper = ((pbgra >> shift) & 255) / 255. + white;
            return linear(paper + (pigment - paper) * alpha);
        };
        return .2126 * channel(16, ink.r) + .7152 * channel(8, ink.g) + .0722 * channel(0, ink.b);
    };
    const double paper = y(0), text = y(ink.a);
    return (std::max(paper, text) + .05) / (std::min(paper, text) + .05);
}

void check_tool_cards(Canvas& canvas, IWICImagingFactory* wic) {
    ComPtr<IWICBitmap> bitmap;
    const bool ready = SUCCEEDED(wic->CreateBitmap(96, 64, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap)) &&
        canvas.attach_bitmap(nullptr, 96, bitmap.Get());
    check(ready, "tool glass pixel target");
    if (!ready) return;

    Scene scene;
    scene.layers.front().viewport = D2D1::RectF(0, 0, 96, 64);
    auto& card = scene.widgets.emplace_back();
    card.control = CompactControl::card;
    card.rect = D2D1::RectF(8, 8, 88, 56);
    auto& field = scene.widgets.emplace_back();
    field.kind = Kind::field;
    field.compact = true;
    field.rect = D2D1::RectF(40, 16, 80, 48);
    field.id = "help.search";
    field.focusable = true;
    check(scene.field_at(41, 17) == &field && scene.field_right_inset(field) >= 32, "field padding and trailing search action");
    field.enabled = false;
    check(!scene.field_at(41, 17), "disabled field does not take focus on its edge");
    field.enabled = true;
    field.look.clip_bottom = 40;
    check(!scene.field_at(41, 17), "partially revealed field is not a target");
    field.look = {};
    field.id = "account.account";
    Interaction focus;
    const auto read = [&](const Palette& palette, bool glass, int row_y = 32) {
        std::array<DWORD, 96> pixels{};
        if (!canvas.begin()) {
            check(false, "begin glass card frame");
            return pixels;
        }
        // WIC has no compositor. Supply the tint used by the native HWND for this scene.
        paint(canvas, palette, scene, focus, 96, 64, 0, scene.backdrop(palette, glass));
        const WICRect row{0, row_y, 96, 1};
        check(canvas.end() && SUCCEEDED(bitmap->CopyPixels(&row, 96 * 4, 96 * 4, reinterpret_cast<BYTE*>(pixels.data()))),
              "read glass card pixels");
        return pixels;
    };
    for (bool dark : {false, true}) {
        const auto palette = make_palette(dark, false);
        const auto glass = read(palette, true);
        check(std::abs(int(glass[0] >> 24) - (dark ? 181 : 158)) <= 1 &&
              std::abs(int(glass[24] >> 24) - (dark ? 185 : 192)) <= 1,
              "window and card retain distinct amounts of blur");
        scene.flyout = true;
        const auto flyout = read(palette, true);
        check(std::abs(int(flyout[24] >> 24) - (dark ? 190 : 231)) <= 1,
              "tool card tint never leaks into the tray");
        scene.guide_note = true;
        const auto note = read(palette, true);
        check(std::abs(int(note[0] >> 24) - (dark ? 173 : 153)) <= 1 && (note[0] >> 24) < (glass[0] >> 24) &&
              (read(palette, false)[0] >> 24) == 255, "guide transmits more background, with a solid fallback");
        scene.guide_note = false;
        scene.flyout = false;
        scene.panel = true;
        check(read(palette, true) == flyout, "detaching keeps the same tint");
        scene.panel = false;
        scene.menu = true;
        const auto menu = read(palette, true);
        scene.menu = false;
        scene.dialog = true;
        const auto dialog = read(palette, true);
        check((glass[0] >> 24) < (flyout[0] >> 24) && (flyout[0] >> 24) < (menu[0] >> 24) &&
              (menu[0] >> 24) < (dialog[0] >> 24) && (dialog[0] >> 24) < 255,
              "settings, panel, menu and confirmation use distinct tints");
        check((read(make_palette(dark, true), true)[0] >> 24) == 255 && (read(palette, false)[0] >> 24) == 255,
              "confirmation keeps a solid fallback and honors high contrast");
        scene.dialog = false;
        for (const auto bg : {glass[0], glass[24], flyout[0], note[0], menu[0], dialog[0]}) {
            for (bool bright : {false, true}) {
                check(contrast_on_glass(bg, bright, palette.on_glass().text_secondary) >= 4.5 &&
                      contrast_on_glass(bg, bright, D2D1::ColorF(palette.glass_link >> 8)) >= 4.5,
                      "glass captions and links stay legible against both desktop extremes");
            }
        }
        const auto solid = read(palette, false);
        check((solid[0] >> 24) == 255 && (solid[24] >> 24) == 255 &&
              std::abs(int(solid[24] & 255) - (dark ? 43 : 251)) <= 1, "opaque tool keeps its original card fill");
        const auto packed = [](std::uint32_t rgb) { return (rgb >> 8) | 0xFF000000u; };
        check(glass[60] == packed(palette.glass_field) && (solid[60] >> 24) == 255,
              "native edit backing stays fully opaque on both surfaces");
        focus.focused = field.id;
        field.look.on_color = 0;
        const auto start = read(palette, true, 46)[60];
        field.look.on_color = .5f;
        const auto during = read(palette, true, 46)[60];
        field.look.on_color = 1;
        const auto end = read(palette, true, 46)[60];
        check(start != during && during != end && start != end && read(palette, true)[60] == packed(palette.glass_field_focus),
              "focus line fades independently of the solid native typing surface");
        focus.focused.clear();
        field.look = {};
        check(!make_palette(dark, true).on_glass().glass_ink, "high contrast retains the user's colors");
        const auto contrast = read(make_palette(dark, true), true);
        check((contrast[0] >> 24) == 255 && contrast[24] == contrast[0], "high contrast has a solid system background");
        check(read(palette, true) == glass, "returning to glass restores the same pixels");
    }
}

void check_surface(Canvas& canvas, IWICImagingFactory* wic, int dpi, bool dark, bool alpha) {
    const int width = MulDiv(300, dpi, 96), height = MulDiv(180, dpi, 96);
    const auto format = alpha ? GUID_WICPixelFormat32bppPBGRA : GUID_WICPixelFormat32bppBGR;
    ComPtr<IWICBitmap> bitmap;
    const bool attached = SUCCEEDED(wic->CreateBitmap(width, height, format, WICBitmapCacheOnLoad, &bitmap)) &&
        canvas.attach_bitmap(nullptr, static_cast<float>(dpi), bitmap.Get());
    check(attached, "offscreen Direct2D target");
    if (!attached) return;

    auto colors = make_palette(dark, alpha);
    if (alpha) colors.background.a = colors.surface.a = 0.6f;
    const RECT dirty{0, MulDiv(60, dpi, 96), width, MulDiv(120, dpi, 96)};
    Scene sc;
    sc.layers[0].viewport = D2D1::RectF(0, 0, 300, 180);
    Builder builder(sc, canvas, 0, 16, 268, 6);
    builder.text(L"Sample", TextStyle::panel_title);
    builder.set_y(60);
    motion::LineInput frame;
    frame.position = motion::Position::connected;
    frame.tone = motion::Tone::normal;
    frame.lift = 1;
    add_signal_line(builder, frame).focusable = true;
    builder.set_y(145);
    builder.text(L"Footer", TextStyle::body);
    sc.layers[0].content_height = builder.y();
    check(!canvas.update_motion(sc, true, true), "reduced frame is static");

    Interaction interaction;
    auto draw = [&](bool partial, float opacity = 1.0f) {
        canvas.reset_drawn_text_layouts_for_testing();
        std::vector<DWORD> pixels(static_cast<std::size_t>(width * height));
        if (!canvas.begin(opacity)) {
            check(false, "begin offscreen frame");
            return pixels;
        }
        check(canvas.partial_frame() == partial, "retained frame validity");
        paint(canvas, colors, sc, interaction, 300, 180, 0);
        canvas.reveal(sc.backdrop(colors, canvas.has_backdrop()), opacity);
        check(canvas.end(), "offscreen paint");
        check((canvas.drawn_text_layouts_for_testing() == 0) == partial, "unrelated text is skipped only for local frames");
        check(SUCCEEDED(bitmap->CopyPixels(nullptr, width * 4, width * height * 4,
                                           reinterpret_cast<BYTE*>(pixels.data()))), "pixel readback");
        return pixels;
    };

    canvas.set_dirty_rect(dirty);
    const auto first = draw(false);
    if (alpha) check((first[0] >> 24) == 153, "transparent source retained");
    if (colors.high_contrast) colors.focus_ring.a = 0;
    interaction.focused = "home.signal";
    canvas.set_dirty_rect(dirty);
    const auto focused = draw(true);
    const auto changed = [&](int x, int y) {
        const auto offset = static_cast<std::size_t>(MulDiv(y, dpi, 96) * width + MulDiv(x, dpi, 96));
        return focused[offset] != first[offset];
    };
    check(changed(9, 74) && changed(291, 74) && changed(150, 64) && changed(150, 100),
          "all four keyboard focus edges are visible inside the full-width signal");
    check(!changed(150, 105) && !changed(4, 74), "focus avoids station labels and window edges");
    check(focused == draw(false), "local and full frames preserve the same keyboard focus");
    interaction.focused.clear();
    canvas.set_dirty_rect(dirty);
    check(first == draw(true), "removing focus leaves no paint outside the signal strip");
    Widget spinner;
    spinner.kind = Kind::spinner;
    spinner.rect = D2D1::RectF(232, 126, 244, 138);
    sc.widgets.push_back(spinner);
    const RECT animation{MulDiv(230, dpi, 96), MulDiv(124, dpi, 96),
                         MulDiv(246, dpi, 96), MulDiv(140, dpi, 96)};
    canvas.set_dirty_rect(animation, true);
    const auto spinning = draw(true);
    check(first != spinning && spinning == draw(false), "spinner damage matches a full redraw");
    sc.widgets.pop_back();
    canvas.set_dirty_rect(animation, true);
    check(first == draw(true), "retiring spinner preserves adjacent content");
    if (alpha) {
        colors.background.a = .84f;
        const auto start = draw(false, .72f);
        const auto mid = draw(false, .86f);
        const auto end = draw(false);
        check(start[0] == mid[0] && mid[0] == end[0] && (end[0] >> 24) == 214,
              "glass tint is constant during a content reveal");
        check(start != mid && mid != end, "content fades independently of the backdrop");
        colors.background.a = .6f;
        check(first == draw(false), "translucent content layer is released");
    } else {
        const auto revealed = draw(false, 0.72f);
        int max_error = 0, contrast = 0;
        for (std::size_t i = 0; i < first.size(); ++i) {
            for (const int shift : {0, 8, 16}) {
                const auto channel = [shift](DWORD color) { return int((color >> shift) & 255); };
                const int background = channel(first[0]), foreground = channel(first[i]);
                const int expected = (foreground * 72 + background * 28 + 50) / 100;
                contrast = std::max(contrast, std::abs(foreground - background));
                max_error = std::max(max_error, std::abs(channel(revealed[i]) - expected));
            }
        }
        // D2D rounds the premultiplied brush and blend destination separately.
        check(contrast > 80 && max_error <= 2, "initial content blends into the final background");
        canvas.set_dirty_rect(dirty);
        check(revealed == draw(false, 0.72f), "reveal redraws all content without accumulating alpha");
        canvas.set_dirty_rect(dirty);
        check(first == draw(false), "first fully opaque frame restores the complete original rendering");
        canvas.set_dirty_rect(dirty);
        check(first == draw(true), "local signal repaint resumes after the reveal");
    }
    auto& next = *sc.signal_input;
    next.position = motion::Position::uncertain;
    next.tone = motion::Tone::warning;
    next.lift = 0;
    canvas.update_motion(sc, true, true);
    canvas.set_dirty_rect(dirty);
    const auto local = draw(true);
    check(first != local, "new line has visible content");
    check(std::equal(first.begin(), first.begin() + width * dirty.top, local.begin()) &&
          std::equal(first.begin() + width * dirty.bottom, first.end(), local.begin() + width * dirty.bottom),
          "no damage outside the line");
    canvas.set_dirty_rect(dirty);
    check(local == draw(true), "transparent backgrounds do not accumulate");
    check(local == draw(false), "local and full frame are identical");
    canvas.set_dirty_rect({0, dirty.top - 1, width, dirty.bottom});
    draw(false);
    canvas.set_dpi(static_cast<float>(dpi));
    canvas.set_dirty_rect(dirty);
    draw(false);
    canvas.resize(width, height);
    canvas.set_dirty_rect(dirty);
    draw(false);
    next.busy = true;
    sc.layers[0].scroll = 140;
    check(!canvas.update_motion(sc, true, false), "offscreen signal has no timer");
    sc.layers[0].scroll = 0;
    sc.layers.emplace_back();
    check(!canvas.update_motion(sc, true, false), "covered signal has no timer");
}

std::vector<DWORD> icon_pixels(HICON icon, int size) {
    ICONINFO info{};
    if (!icon || !GetIconInfo(icon, &info)) {
        check(false, "rendered icon");
        return {};
    }
    BITMAP bitmap{};
    check(info.hbmColor && GetObjectW(info.hbmColor, sizeof bitmap, &bitmap) &&
          bitmap.bmWidth == size && bitmap.bmHeight == size && bitmap.bmBitsPixel == 32, "tray DPI and alpha");
    BITMAPINFO header{};
    header.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    header.bmiHeader.biWidth = size;
    header.bmiHeader.biHeight = -size;
    header.bmiHeader.biPlanes = 1;
    header.bmiHeader.biBitCount = 32;
    std::vector<DWORD> px(static_cast<std::size_t>(size * size));
    HDC dc = CreateCompatibleDC(nullptr);
    check(dc && info.hbmColor && GetDIBits(dc, info.hbmColor, 0, size, px.data(), &header, DIB_RGB_COLORS) == size,
          "tray pixel readback");
    if (dc) DeleteDC(dc);
    if (info.hbmColor) DeleteObject(info.hbmColor);
    if (info.hbmMask) DeleteObject(info.hbmMask);
    bool edge = false, ink = false, valid = true;
    for (const auto p : px) {
        const auto alpha = p >> 24;
        edge |= alpha && alpha < 255;
        ink |= alpha > 125;
        valid &= (p & 255) <= alpha && ((p >> 8) & 255) <= alpha && ((p >> 16) & 255) <= alpha;
    }
    check(edge && ink && valid, "antialiased premultiplied tray image");
    return px;
}

void check_tray() {
    TrayGlyphs glyphs;
    double now = 1;
    for (int size : {16, 20, 24, 28, 32, 48, 64}) {
        std::vector<DWORD> previous;
        for (bool dark : {false, true}) {
            std::set<std::vector<DWORD>> distinct;
            std::vector<DWORD> idle;
            for (const auto state : {"online", "idle", "attention", "disconnected", "busy"}) {
                const auto icon = glyphs.get(state, dark, size, false, now);
                check(!glyphs.interval_ms() && icon == glyphs.get(state, dark, size, false, now), "static icon reused");
                auto pixels = icon_pixels(icon, size);
                if (std::string_view(state) == "online") {
                    check(previous != pixels, "taskbar appearance refresh");
                    previous = pixels;
                }
                if (std::string_view(state) == "idle") idle = pixels;
                if (std::string_view(state) == "attention") {
                    std::size_t changed = 0;
                    for (std::size_t i = 0; i < std::min(pixels.size(), idle.size()); ++i)
                        changed += ((idle[i] >> 24) > 96) != ((pixels[i] >> 24) > 96);
                    check(changed >= static_cast<std::size_t>(size), "idle differs from failed check even in grayscale");
                }
                distinct.insert(std::move(pixels));
            }
            check(distinct.size() == 5, "five distinct tray states");
            glyphs.get("idle", dark, size, true, now);
            check(!glyphs.interval_ms(), "idle has no timer");
            std::set<HICON> cycle;
            for (int frame = 0; frame < 100; ++frame) {
                now += 1.0 / 60;
                const auto icon = glyphs.get("busy", dark, size, true, now);
                check(icon && glyphs.get("busy", dark, size, true, now) == icon, "duplicate time reuses icon");
                if (frame >= 10) cycle.insert(icon);
            }
            check(cycle.size() <= motion::Wave::half_cycle + 1 &&
                  (limit_motion() ? cycle.size() == 1 : cycle.size() > 1), "bounded wave cache and energy policy");
            for (int frame = 0; frame < 15; ++frame)
                glyphs.get("online", dark, size, true, now += 1.0 / 60);
            check(!glyphs.interval_ms(), "online settles without continued redraw");
        }
    }
    glyphs.clear();
    glyphs.clear();
    check(!glyphs.interval_ms(), "cache release stops animation");
}
}  // namespace

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    {
        ControlTransition transition;
        check(transition.update(false, 0, true) == 0 && transition.update(true, 1, true) == 0,
              "a control is stable on first paint and starts moving from the old value");
        const auto midpoint = transition.update(true, 1.04, true);
        check(midpoint > 0 && midpoint < 1 && transition.update(false, 1.04, true) == midpoint,
              "an interrupted selection starts at the current position");
        check(transition.update(false, 1.23, true) == 0 && transition.update(true, 1.24, false) == 1,
              "controls settle and respect reduced motion");
        for (bool dark : {false, true}) {
            Scene panel;
            const auto palette = make_palette(dark, false);
            panel.flyout = true;
            const auto glass = panel.backdrop(palette, true);
            const auto solid = panel.backdrop(palette, false);
            check(glass.r == solid.r && glass.g == solid.g && glass.b == solid.b && solid.a == 1 &&
                  std::abs(glass.a - (dark ? .73f : .68f)) < .003f, "tray tint matches the opaque fallback");
            panel.flyout = false;
            const auto tool = panel.backdrop(palette, true);
            check(std::abs(tool.a - (dark ? .71f : .62f)) < .003f && tool.r == palette.background.r,
                  "utility windows soften the backdrop behind translucent cards");
            check(panel.backdrop(palette, false).r == palette.background.r &&
                  panel.backdrop(make_palette(dark, true), true).a == 1, "window and high contrast backgrounds");
        }
        check_visibility();
        check_history_release();
    check_adjacent_warnings();
        for (int hz : {60, 120}) {
            check_disclosure_motion(hz);
            check_gestures(hz);
        }
        ComPtr<IWICImagingFactory> wic;
        Canvas canvas;
        const bool ready = SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                                       IID_PPV_ARGS(wic.GetAddressOf()))) && canvas.init();
        check(ready, "WIC and Direct2D");
        if (ready) {
            check_disclosure_clip(canvas, wic.Get());
            check_sheet_geometry();
            check_tool_cards(canvas, wic.Get());
            for (int dpi : {96, 120, 144, 168, 192}) {
                for (bool history : {false, true}) check_hit_area(canvas, history, dpi);
                for (bool dark : {false, true})
                    for (bool alpha : {false, true}) check_surface(canvas, wic.Get(), dpi, dark, alpha);
            }
        }
        check_tray();
        const auto gdi = GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS);
        const auto user = GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
        check_tray();
        check(GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) <= gdi, "no leaked GDI handles");
        check(GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS) <= user, "no leaked USER handles");
    }
    CoUninitialize();
    std::printf("%d native motion checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
