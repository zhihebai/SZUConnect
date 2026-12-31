// 控件动效引擎的单元测试。纯计算，任何平台都能跑。
#include "widget_motion.hpp"

#include <cmath>
#include <cstdio>

using namespace szu::app;

namespace {
int failures = 0;
void check(bool ok, const char* what) {
    if (ok) return;
    ++failures;
    std::printf("FAIL %s\n", what);
}

void states() {
    WidgetMotion m;
    WidgetLook look;
    m.begin(0, true);
    m.feel("t", false, false, 0, look);
    check(!m.end() && look.on == 0 && look.hover == 0, "a control appears in its final state");
    m.begin(1, true);
    m.feel("t", true, false, 1, look);
    check(m.end() && look.on == 0, "a change starts from the old value");
    double last = 0;
    bool rising = true;
    for (double t = 1; t < 1.3; t += .016) {
        m.begin(t, true);
        m.feel("t", true, false, 1, look);
        rising &= look.on >= last - 1e-9;
        last = look.on;
        m.end();
    }
    check(rising && last > .99, "the switch only moves forward");
    m.begin(1.4, true);
    m.feel("t", true, false, 1, look);
    check(!m.end() && look.hover == 1, "no more frames once everything has settled");

    m.begin(2, true);
    m.feel("t", false, false, 0, look);
    m.begin(2.05, true);
    m.feel("t", false, false, 0, look);
    const double middle = look.on;
    m.begin(2.051, true);
    m.feel("t", false, false, 1, look);
    check(std::abs(look.on - middle) < .05, "reversing halfway does not jump");
    m.begin(10, false);
    m.feel("t", false, false, 1, look);
    check(look.on == 1 && !m.end(), "reduced motion goes straight to the end");
}

void field_focus() {
    WidgetMotion motion;
    WidgetLook look;
    const auto sample = [&](double now, bool focused, bool animate = true) {
        motion.begin(now, animate);
        motion.field("account.account", focused, look);
        return motion.end();
    };
    check(!sample(0, false) && look.on_color == 0, "field starts at rest");
    check(sample(1, true) && sample(1.02, true) && look.on_color > 0 && look.on_color < 1,
          "field focus follows a short color transition");
    const auto before = look.on_color;
    check(sample(1.02, false) && look.on_color == before, "field blur reverses at the current color");
    check(!sample(1.11, false) && look.on_color == 0, "field settles before another edit");
    check(!sample(1.12, true, false) && look.on_color == 1, "reduced motion applies focus immediately");
}

void control_reversals() {
    WidgetMotion m;
    WidgetLook look;
    const auto frame = [&](double now, bool down, bool on, bool animate = true) {
        m.begin(now, animate);
        m.feel("switch", down, down, on ? 1 : 0, look);
        return m.end();
    };
    check(!frame(0, false, false), "resting control has no active tracks");
    check(frame(1, true, true) && look.sampled && look.hover == 0 && look.press == 0,
          "pressing directly starts from rest without a full hover frame");
    frame(1.01, true, true);
    const auto before = look;
    check(before.hover == before.press && before.on_color > 0 && before.on_color < .2 &&
          before.knob_on > .15 && before.knob_on < .25,
          "press, switch colour and displacement sample their own CSS timing curves");
    check(frame(1.01, false, false) && look.knob_on == before.knob_on &&
          look.on_color == before.on_color && look.knob_press == before.knob_press,
          "reversal starts with the exact material, thumb shape and position on screen");
    check(frame(1.03, false, false) && look.hover == 0 && look.press == 0 &&
          look.on_color == 0 && look.knob_on > 0,
          "a short press releases its colour while the slower thumb is still travelling");
    check(!frame(1.08, false, false) && look.knob_on == 0 && look.knob_press == 0,
          "short reversals settle and release the frame clock early");
    frame(2, true, true);
    check(!frame(2, false, false) && look.press == 0 && look.knob_on == 0,
          "a same-frame cancellation leaves no invisible animation");
    frame(3, true, true);
    frame(3.1, false, false);
    check(!frame(3.12, true, true, false) && look.press == 1 && look.knob_press == 1 &&
          look.on_color == 1 && look.knob_on == 1,
          "disabling motion during reversal settles every channel");
}

void checkbox_material() {
    WidgetMotion m;
    WidgetLook look;
    const auto frame = [&](double time, bool checked, bool animate = true) {
        m.begin(time, animate);
        m.feel("website", false, false, checked ? 1 : 0, look, true);
        return m.end();
    };
    check(!frame(0, true) && look.on_color == 1 && look.on == 1,
          "already selected website appears checked, without replaying the stroke");
    frame(1, false);
    check(frame(1.040, false) && look.on > 0 && look.on < 1 && look.on == look.on_color,
          "unchecking retracts the mark together with its background");
    check(!frame(1.084, false) && look.on == 0 && look.on_color == 0,
          "unchecking stops after 83ms with no hidden switch travel");

    frame(2, true);
    check(frame(2.039, true) && look.on == 0 && look.on_color > 0 && look.on_color < 1,
          "only the background changes during the 40ms lead-in");
    check(frame(2.084, true) && look.on_color == 1 && look.on > 0 && look.on < 1,
          "the stroke continues after the box has reached the accent colour");
    check(frame(2.289, true) && !frame(2.291, true) && look.on == 1,
          "the 250ms stroke ends after the lead-in and releases the clock");

    frame(3, false);
    frame(3.020, false);
    const auto mark = look.on, color = look.on_color;
    check(frame(3.020, true) && look.on == mark && look.on_color == color &&
          frame(3.030, true) && look.on > mark && look.on_color > color,
          "reversing a partially drawn mark is continuous and skips the lead-in");
    frame(4, false, false);
    frame(5, true);
    check(frame(5.020, false) && look.on == 0 && !frame(5.120, false) && look.on == 0,
          "cancelling in the lead-in cannot leave a delayed checkmark");
    frame(6, true);
    check(!frame(6.010, true, false) && look.on == 1 && look.on_color == 1 &&
          !frame(6.020, false, false) && look.on == 0 && look.on_color == 0,
          "reduced motion immediately settles both box and stroke");
}

void rows() {
    WidgetMotion m;
    m.begin(3, true);
    m.place("a", 0, 48);
    m.place("b", 48, 96);
    m.settle(3, true, true);
    WidgetLook b;
    m.follow("b", b, false);
    check(b.dy == 0 && b.alpha == 1, "the first layout does not slide");
    m.place("a", 0, 48);
    m.place("n", 48, 100);
    m.place("b", 100, 148);
    m.settle(3.5, true, true);
    m.begin(3.5, true);
    WidgetLook n;
    b = {};
    m.follow("b", b, false);
    m.follow("n", n, false);
    check(std::abs(b.dy + 52) < 1e-6 && n.alpha == 0 && m.end(), "rows below slide from where they were, new rows start transparent");
    m.begin(3.95, true);
    b = {};
    n = {};
    m.follow("b", b, false);
    m.follow("n", n, false);
    check(std::abs(b.dy) < 1e-6 && n.alpha == 1 && !m.end(), "both arrive");
    m.place("a", 0, 48);
    m.place("b", 48, 96);
    m.settle(5, true, false);
    m.begin(5, true);
    b = {};
    m.follow("b", b, false);
    check(b.dy == 0 && !m.end(), "another page never slides rows across");
}

void pill_page_spin() {
    WidgetMotion m;
    float left = 0, right = 0;
    m.begin(5, true);
    m.pill(10, 20, left, right);
    check(left == 10 && right == 30, "the marker starts under its tab");
    m.begin(6, true);
    m.pill(110, 20, left, right);
    m.begin(6.08, true);
    m.pill(110, 20, left, right);
    check(right - left > 30, "it stretches on the way");
    m.begin(6.4, true);
    m.pill(110, 20, left, right);
    check(left == 110 && right == 130, "and settles at the same width");

    m.turn_page(9, 1, true);
    m.begin(9, true);
    WidgetLook page;
    m.page(page);
    check(page.dx == 36 && page.alpha == 0, "the incoming page starts 36 DIP towards the selected tab");
    m.begin(9.4, true);
    page = {};
    m.page(page);
    check(page.dx == 0 && page.alpha == 1, "and lands in place");
    for (const bool focus : {true, false}) {
        m.turn_page(10, -1, true);
        m.begin(10.05, true);
        if (focus) m.finish_page();
        else m.turn_page(10.05, 1, false);
        page = {};
        m.page(page);
        check(!m.turning() && page.dx == 0 && page.alpha == 1, "an interrupted page accepts input at full opacity");
    }

    m.begin(7, true);
    m.spin(true);
    m.begin(7.3, true);
    const float before = m.spin(true);
    m.begin(7.31, true);
    const float after = m.spin(false);
    check(after >= before - .01f && after - before < 12, "stopping the arrow does not jump");
    m.begin(8.2, true);
    check(m.spin(false) == 0 && !m.end(), "it finishes the turn upright");
}
}  // namespace

int main() {
    states();
    field_focus();
    control_reversals();
    checkbox_material();
    rows();
    pill_page_spin();
    std::printf("Widget motion: %d failures.\n", failures);
    return failures ? 1 : 0;
}
