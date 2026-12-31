#include "link_motion.hpp"
#include <cstdlib>
#include <iostream>
#include <random>
#include <string_view>

namespace {
using namespace szu::app::motion;
std::size_t checks = 0;

void check(bool ok, std::string_view reason) {
    ++checks;
    if (ok) return;
    std::cerr << "FAIL " << reason << '\n';
    std::exit(1);
}

bool near(double a, double b, double eps = 1e-8) { return std::abs(a - b) < eps; }
LineInput online(double width = 300) {
    LineInput input;
    input.position = Position::connected;
    input.tone = Tone::normal;
    input.lift = 1;
    input.width = width;
    return input;
}
LineInput down(Position p, double width = 300, double lift = 0) {
    auto input = online(width);
    input.position = p;
    input.tone = Tone::warning;
    input.lift = lift;
    return input;
}

void step(LinkMotion& line, int n, double dt) {
    for (int i = 0; i < n; ++i) line.step(dt);
}

void settle(LinkMotion& line, int hz) {
    step(line, 3 * hz, 1.0 / hz);
    check(!line.live(), "finite motion returns to idle");
    const auto age = line.pose().elapsed;
    check(!line.step(100) && age == line.pose().elapsed, "idle step costs no simulation time");
}

Point tip(const LinkMotion& line, double width) {
    Drawing drawing;
    return line.trace(drawing, width - 22, 1);
}

void resting_geometry() {
    Drawing d;
    LinkMotion line;
    check(!line.live() && !line.step(1), "unbound line");
    line.draw(d);
    check(d.shapes.empty(), "unbound line draws nothing");
    auto in = online();
    check(line.aim(in) && !line.aim(in), "identical input ignored");
    check(!line.live(), "settled open line");
    line.draw(d);
    check(d.shapes.size() == 3 && d.segments.size() == 2, "idle path uses a single cubic");
    check(d.segments.back().verb == Verb::cubic && d.segments.back().to == Point{273, 20}, "taut trace");
    check(d.shapes[1].origin == Point{278, 20} && d.shapes[1].paint.ink == Ink::green, "reachable socket");
    in = down(Position::disconnected);
    in.reduce = true;
    line.aim(in);
    line.draw(d);
    check(!line.live() && d.shapes.size() == 3, "short stub, tip and socket");
    check(d.shapes[1].radius == 2.8 && d.shapes[1].origin == Point{37, 39.8}, "stub length 66");
    in.position = Position::network;
    in.tone = Tone::inactive;
    in.lift = 0.5;
    line.aim(in);
    line.draw(d);
    check(d.shapes[1].paint.ink == Ink::ink, "inactive tip");
    check(d.shapes[3].origin == Point{150, 20} && d.shapes[3].kind == Kind::ring, "unproved station");
    in.position = Position::campus;
    in.tone = Tone::danger;
    in.lift = 0;
    line.aim(in);
    line.draw(d);
    check(d.shapes[1].paint.ink == Ink::red && d.shapes[3].kind == Kind::disk, "blocked campus trace");
    check(d.shapes[1].origin == Point{214, 47}, "campus tip at nominal width");
    in.position = Position::uncertain;
    line.aim(in);
    line.draw(d);
    check(d.shapes.size() == 4 && d.shapes[1].paint.dot_spacing == 6, "uncertain dotted arch without tip");
    check(d.segments.back().verb == Verb::quadratic && d.segments.back().control1 == Point{154, 50}
        && d.segments.back().to == Point{272, 20}, "uncertain arch coordinates");
    in.visible = false;
    line.aim(in);
    line.draw(d);
    check(d.shapes.empty() && d.segments.empty(), "hidden ignores old drawing");
}

void transitions(int hz, double width) {
    const double dt = 1.0 / hz;
    const auto up = online(width);
    const auto lost = down(Position::disconnected, width);
    const auto campus = down(Position::campus, width);
    const auto vague = down(Position::uncertain, width);
    LinkMotion m;
    m.aim(lost);
    m.reveal();
    check(m.pose().lift.value == 1 && m.live(), "reveal loose line");
    for (int i = 0; i < hz; ++i) {
        m.step(dt);
        const auto p = tip(m, width);
        check(p.x >= 37 && p.x <= width - 27 + 1e-8 && p.y >= 19.99, "stub stays within endpoints");
    }
    settle(m, hz);
    check(tip(m, width) == Point{37, 39.8}, "stub settles");
    m.aim(down(Position::network, width, 0.5));
    check(m.pose().bend.value == 4 && m.pose().reach.value == 66, "retarget starts from rendered stub");
    step(m, hz / 10, dt);
    check(m.pose().reach.value > 66 && m.pose().reach.value < 150, "cable unrolls");
    m.aim(vague);
    settle(m, hz);
    m.aim(up);
    step(m, hz / 5, dt);
    check(m.pulses().size() == 1 && m.pulses().front().waiting, "dashed arc waits for full contact");
    check(m.pulses().front().amplitude() == 0, "no pulse while approaching");
    auto reversed = m;
    const auto before = tip(reversed, width);
    const auto bend = reversed.pose().bend.value;
    reversed.aim(campus);
    const auto after = tip(reversed, width);
    check(after == before && reversed.pose().bend.value == bend, "200 ms reversal never teleports bend");
    check(reversed.pulses().empty(), "reversal cancels pending landing");
    settle(reversed, hz);
    auto into_history = m;
    auto past = up;
    past.history = std::make_shared<Timeline>();
    into_history.aim(past);
    check(into_history.pulses().empty(), "empty history cancels pending landing");
    bool reached = false;
    double peak = 0;
    for (int i = 0; i < hz; ++i) {
        m.step(dt);
        if (!m.pulses().empty()) {
            const auto& w = m.pulses().front();
            peak = (std::max)(peak, w.amplitude());
            if (!w.waiting) {
                reached = true;
                check(m.pose().lift.value == 1 && m.pose().sag.value == 0, "impact only at contact");
                check(near(tip(m, width).x, width - 27), "horizontal endpoint stays pinned");
            }
        }
    }
    check(reached && peak > 8 && peak <= 9, "single full-strength recovery");
    settle(m, hz);
    for (const auto lift : {0.06, 0.34, 0.64, 0.90, 0.82, 0.5, 0.0}) {
        const auto from = m.pose().lift.value;
        m.aim(down(Position::campus, width, lift));
        check(m.pose().lift.value == from && m.pose().lift.target == lift, "stage retarget preserves lift");
        settle(m, hz);
        check(m.pose().lift.value == lift && m.pose().middle.value == 1 &&
              m.pose().bend.value == std::round(width / 2), "held stage pose");
    }
    m.aim(up);
    step(m, hz / 10, dt);
    const auto fade = m.pose().endpoint;
    check(fade > 0.79 && fade < 0.81, "CSS ease halfway through endpoint transition");
    m.aim(campus);
    check(m.pose().endpoint == fade && m.pose().lift.speed > 0, "retarget keeps current opacity and speed");
    settle(m, hz);
}

void input_and_power(int hz) {
    const double dt = 1.0 / hz;
    auto in = online();
    LinkMotion line;
    line.aim(in);
    in.busy = true;
    line.aim(in);
    line.step(dt);
    const auto sweep = line.pose().sweep.value;
    check(line.pulses().empty() && sweep > 0 && sweep < 1, "busy builds smoothly without false result");
    in.busy = false;
    line.aim(in);
    check(line.pulses().empty() && line.pose().sweep.value == sweep, "cancel leaves no success pulse");
    settle(line, hz);
    in.result = 42;
    line.aim(in);
    in.cursor = 12;
    line.aim(in);
    check(line.pulses().size() == 1 && line.pulses()[0].strength == 3, "one pulse per fresh sample");
    in.result = 43;
    line.aim(in);
    check(line.pulses().size() == 1, "no duplicate impulse within 350 ms");
    settle(line, hz);
    in.probing = in.busy = true;
    line.aim(in);
    line.aim(in);
    check(line.pulses().size() == 1 && line.pulses()[0].strength == 6, "probe onset once");
    ++in.attachment;
    in.probing = in.busy = false;
    line.aim(in);
    check(line.pulses().size() == 1 && line.pulses()[0].strength == 9, "handoff removes old network pulse");
    settle(line, hz);
    check(LineInput::drag(40) == 17 && LineInput::drag(-40) == -17, "drag limit");
    check(LineInput::hover(44) == 0 && LineInput::hover(38) == 4.5 && LineInput::press(0) == 4.5, "pointer envelope");
    in.cursor = 140;
    in.pull = LineInput::press(18);
    line.aim(in);
    line.step(dt);
    if (hz == 60) check(near(line.pose().hover.value, 1.34465625), "two spring substeps");
    for (double travel : {-17.0, 17.0}) {
        auto held = line;
        auto release = in;
        release.pull = 0;
        release.released_pull = travel;
        ++release.release;
        release.busy = release.probing = true;
        held.aim(release);
        held.aim(release);
        check(held.pulses().size() == 1 && held.pulses()[0].amplitude() == 0, "release shares one probe impulse");
        step(held, hz / 20, dt);
        const double a = held.pulses()[0].amplitude();
        check(std::abs(a) > 10 && a * travel < 0, "drag recoil direction");
        for (int i = 0; i < 25; ++i) { ++release.release; held.aim(release); }
        check(held.pulses().size() == 4, "flicks remain bounded");
        release.reduce = true;
        held.aim(release);
        check(!held.live() && held.pulses().empty() && held.pose().hover.value == 0, "reduced motion settles immediately");
        release.visible = false;
        release.reduce = false;
        held.aim(release);
        const double frozen = held.pose().elapsed;
        step(held, 1000, dt);
        check(!held.live() && frozen == held.pose().elapsed, "hidden busy line does no frame work");
    }
}

void timeline() {
    auto past = std::make_shared<Timeline>();
    past->samples = {0, 0.25, 0.75, 1};
    past->gaps = {{2, 0.20, 0.30}, {3, 0.75, 0.75}};
    check(past->hit(71, 300) == 2 && past->hit(201, 300) == 3 && !past->hit(133, 300), "gap range hit");
    check(!Timeline{}.nearest(0, 0) && past->nearest(-1, 300) == 0 &&
          past->nearest(136, 300) == 2 && past->nearest(500, 300) == 3, "nearest including ties");
    LinkMotion m;
    auto in = online();
    in.history = past;
    in.selected = 2;
    in.marker = 0.25;
    in.busy = true;
    m.aim(in);
    m.reveal();
    check(m.live() && m.pose().past.value == 0 && !m.busy(), "history reveal suppresses busy loop");
    settle(m, 120);
    Drawing d;
    m.draw(d);
    check(d.shapes.size() == 8, "timeline spans, marks, cursor and socket");
    check(d.shapes[1].origin == Point{71,14} && d.shapes[3].paint.opacity == 0.55, "selection emphasis");
    check(d.shapes[5].origin == Point{71,7}, "scrub alignment");
    in.history.reset();
    in.busy = false;
    m.aim(in);
    step(m, 5, 1.0 / 60);
    check(!m.gaps().empty() && m.pose().past.value < 1, "retiring gaps blend out");
    settle(m, 60);
    check(m.gaps().empty(), "retired history is released");
    m.draw(d);
    check(d.shapes.size() == 3, "no stale cursor outside history");
}

void window_and_tray() {
    for (const auto curve : {move_curve, fade_curve, resize_curve, endpoint_curve}) {
        double prior = 0;
        for (int i = 0; i <= 100; ++i) {
            const auto p = curve(i / 100.0);
            check(p >= prior && p <= 1, "monotonic curve");
            prior = p;
        }
        check(prior == 1, "curve reaches end");
    }
    const Bounds small{100, 40, 330, 142}, large{100, 40, 330, 496};
    PanelPull pull{{300, 100}, small};
    const auto before = pull.update({300, 117}, false, 26);
    const auto after = pull.update({300, 118}, false, 26);
    check(!before.detached && after.detached && after.frame.height == small.height + 26, "drag threshold");
    check(std::abs(after.frame.top + 26 - before.frame.top) <= 2, "drag keeps client anchor");
    const auto back = pull.update({300, 100}, true, 26);
    check(back.detached && back.frame.top + 26 == small.top, "reverse drag stays detached");
    WindowMotion panel;
    for (bool attached : {false, true}) {
        const auto duration = attached ? WindowMotion::attached_duration : WindowMotion::detached_duration;
        panel.show(small, attached, false);
        panel.step(duration - 0.001);
        check(panel.live() && !panel.resizing() && panel.alpha() > 0 && panel.alpha() < 1 && panel.bounds() == small,
              "reveal lasts one full interval at fixed bounds");
        panel.step(0.002);
        check(!panel.live() && panel.alpha() == 1 && panel.bounds() == small, "reveal completes without a geometry change");
        panel.show(small, attached, false);
        panel.resize(large, WindowMotion::pane_duration);
        panel.step(0.016);
        const auto progress = panel.bounds();
        panel.finish_reveal();
        check(panel.alpha() == 1 && panel.bounds() == progress && panel.resizing() && panel.live(),
              "pointer interaction ends reveal without cancelling a concurrent resize");
        panel.step(WindowMotion::pane_duration);
        check(!panel.live() && !panel.resizing() && panel.bounds() == large, "resize completes after early reveal exit");
    }
    panel.show(small, true, false);
    check(panel.offset_y() == -5 && panel.alpha() == 0 && panel.bounds().top == 40, "reveal separate from anchor");
    panel.resize(large);
    for (int i = 0; i < 4; ++i) panel.step(1.0 / 60);
    const double height = panel.bounds().height;
    check(height > small.height && height < large.height, "resize in flight");
    panel.resize(small);
    check(panel.bounds().height == height, "reversal preserves current frame");
    for (int i = 0; i < 9; ++i) panel.step(1.0 / 60);
    check(!panel.live() && panel.bounds() == small && panel.alpha() == 1, "partial reversal shortens duration");
    panel.show(large, false, false);
    check(panel.scale() == 0.96 && panel.offset_y() == 0, "detached reveal");
    panel.resize(small, WindowMotion::pane_duration);
    panel.step(1.0 / 60);
    panel.resize(small);
    panel.step(0.5);
    check(!panel.live() && panel.bounds() == small && panel.scale() == 1, "slow layout cannot prolong resize");
    panel.show(small, false, true);
    check(!panel.live() && panel.alpha() == 1, "no reduced reveal");
    panel.resize(large);
    check(!panel.live() && panel.bounds() == large, "immediate size");
    panel.set_reduced(false);
    panel.resize(small);
    check(panel.live(), "new motion after re-enabling");
    panel.set_reduced(true);
    check(!panel.live() && panel.bounds() == small, "reduced motion during resize");
    panel.set_reduced(false);
    panel.resize(large);
    panel.settle();
    check(!panel.live() && panel.bounds() == large, "settle before user resize");

    TrayMotion tray;
    Drawing d;
    check(Wave::index(0) == 0 && Wave::index(0.35) == 42 && Wave::index(0.7) == 0, "one tray cycle");
    check(Wave::shape(21) == Wave{0, 0.45}, "midpoint hairline");
    tray.aim(Symbol::active, true);
    check(tray.live() && tray.wave() == Wave{}, "tray wave starts at rest");
    tray.step(0.12);
    check(tray.wave() == Wave{2.6, 1}, "tray crest");
    tray.aim(Symbol::connected, true);
    tray.step(0.03);
    const Wave current = tray.wave();
    check(current.amplitude > 0 && current.amplitude < 2.6, "tray landing");
    tray.aim(Symbol::active, true);
    check(tray.wave() == current, "new activity redirects current wave");
    tray.step(0.06);
    tray.aim(Symbol::connected, true);
    for (int i = 0; i < 12; ++i) tray.step(1.0 / 60);
    check(!tray.live() && tray.symbol() == Symbol::connected && tray.wave() == Wave{}, "success settles");
    for (auto symbol : {Symbol::connected, Symbol::cut, Symbol::unknown, Symbol::active, Symbol::disconnected}) {
        tray.aim(symbol, false);
        tray.draw(d);
        check(!tray.live() && !tray.step(1) && d.shapes.size() == 2, "static tray glyph");
        check(d.shapes.back().origin.x == 17.6 && d.shapes.front().paint.ink == Ink::tray, "tray geometry");
    }
}

void scheduling() {
    FrameClock clock;
    check(!clock.pending(), "clock starts idle");
    const auto first = clock.arm(1);
    check(first && !clock.arm(1.004), "one outstanding frame");
    clock.stop();
    const auto second = clock.arm(5);
    check(second && !clock.consume(*first, 5.01) && clock.pending(), "stale callback cannot steal new request");
    const auto dt = clock.consume(*second, 5.02);
    check(dt && near(*dt, 0.02) && !clock.consume(*second, 5.03), "single use ticket");
    clock.stop();
    auto wake = clock.arm(100);
    check(wake && near(clock.consume(*wake, 100.01).value_or(-1), 0.01), "sleep duration excluded");
    check(frame_delta(0.2) == 0.032 && frame_delta(0) == 0.001, "bounded integration step");
    LinkMotion m;
    auto in = online();
    m.aim(in);
    in.release = 1;
    m.aim(in);
    Drawing d;
    clock.stop();
    double t = 0;
    int n = 0;
    while (m.live() && n < 240) {
        const auto token = clock.arm(t);
        check(token.has_value(), "frame ticket");
        t += 1.0 / 120;
        const auto elapsed = clock.consume(*token, t);
        check(elapsed && m.step(*elapsed), "consume advances frame");
        m.draw(d);
        ++n;
    }
    if (!m.live()) clock.stop();
    check(!m.live() && n > 0 && n < 240 && !clock.pending(), "tap auto-stops");
    check(d.segments.back().verb == Verb::cubic, "last paint includes final frame");
}

void churn() {
    std::minstd_rand seed(503);
    LinkMotion m;
    Drawing d;
    auto in = online();
    const double lifts[]{0, 0.06, 0.34, 0.5, 0.64, 0.82, 0.9};
    auto past = std::make_shared<Timeline>();
    past->gaps = {{1, 0.1, 0.25}, {2, 0.6, 0.61}};
    for (int i = 0; i < 12000; ++i) {
        if (i % 7 == 0) {
            in.position = static_cast<Position>(seed() % 5);
            in.tone = in.position == Position::connected ? Tone::normal : Tone::warning;
            in.lift = in.position == Position::connected ? 1 :
                (in.position == Position::campus || in.position == Position::network) ? lifts[seed() % 7] : 0;
            in.width = 210 + static_cast<double>(seed() % 1000);
            in.cursor = in.width * static_cast<double>(seed() % 100) / 100;
            in.pull = LineInput::drag(static_cast<double>(seed() % 50) - 25);
            in.probing = in.busy = seed() % 3 == 0;
            in.history = seed() % 10 == 0 ? past : nullptr;
            in.visible = seed() % 24 != 0;
            in.reduce = seed() % 37 == 0;
            if (seed() % 6 == 0) ++in.attachment;
            if (seed() % 3 == 0) ++in.release;
            m.aim(in);
        }
        m.step(i % 29 == 0 ? 0.7 : 1.0 / (i % 2 == 0 ? 60 : 120));
        m.draw(d);
        bool valid = m.pulses().size() <= 4;
        for (const auto& s : d.shapes) {
            valid &= s.paint.opacity >= 0 && s.paint.opacity <= 1 && s.first + s.count <= d.segments.size();
            valid &= s.kind != Kind::path || s.count > 0;
        }
        for (const auto& s : d.segments)
            valid &= std::isfinite(s.to.x) && std::isfinite(s.to.y) && s.to.x >= 0 && s.to.x <= in.width;
        check(valid, "finite bounded drawing during rapid changes");
        if (!in.visible || in.reduce) check(!m.live(), "suppressed churn needs no clock");
    }
    m.aim(online());
    settle(m, 120);
    in = online();
    in.busy = true;
    m.aim(in);
    step(m, 240, 1.0 / 120);
    m.draw(d);
    const auto shapes = d.shapes.capacity(), segments = d.segments.capacity();
    for (int i = 0; i < 1200; ++i) {
        m.step(1.0 / 120);
        m.draw(d);
        check(shapes == d.shapes.capacity() && segments == d.segments.capacity(), "busy frame reuses geometry buffers");
    }
}

} // namespace

int main() {
    resting_geometry();
    for (const int hz : {60, 120}) {
        for (const double width : {300.0, 493.0, 680.0, 1120.0}) transitions(hz, width);
        input_and_power(hz);
    }
    timeline();
    window_and_tray();
    scheduling();
    churn();
    std::cout << "PASS motion checks=" << checks << " hz=60,120 churn=12000" << '\n';
}
