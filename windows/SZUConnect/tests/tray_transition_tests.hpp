#pragma once

#include "tray_transition.hpp"
#include <array>
#include <limits>

namespace szu::app::motion {

template<class Check>
void test_tray_transition(Check expect) {
    const auto close = [](double a, double b) { return std::abs(a - b) < .00006; };
    const auto sample = [&](const TrayTransition& transition, double extent, double opacity, double text) {
        const auto p = transition.progress().pose();
        expect(close(p.extent, extent) && close(p.opacity, opacity) && close(p.text(), text),
               "tray flight agrees with sampled extent and both alpha curves");
    };
    TrayTransition t;
    t.aim(true, 10);
    expect(t.opening() && t.live() && t.progress() == TrayProgress{}, "zero first open frame");
    t.step(10.05); sample(t, .1115, .1741, 0);
    t.step(10.10); sample(t, .3678, .9575, .0018);
    t.step(10.13); sample(t, .5284, 1, .4104);
    const auto prior = t.progress();
    auto predicted = t;
    predicted.step(10.13 + .007);
    expect(close(t.backdrop().expand, predicted.progress().expand) && prior == t.progress(),
           "backdrop projection follows the clock without advancing the image");
    expect(!t.step(10.09) && !t.step(std::numeric_limits<double>::quiet_NaN()) && t.progress() == prior,
           "clock rejects invalid and stale timestamps");
    t.aim(false, 10.13);
    expect(!t.opening() && t.live() && t.progress() == prior, "reverse keeps the last visible frame");
    t.step(10.13 + 1. / 60); sample(t, .5792, 1, .4157);
    t.step(10.18); sample(t, .5031, 1, .3534);
    expect(t.backdrop().expand < t.progress().expand, "backdrop follows a reversed flight");
    t.step(10.23); sample(t, .2124, .7285, 0);
    t.step(10.33); sample(t, .0185, 0, 0);
    t.step(10.46);
    expect(!t.live() && t.progress() == TrayProgress{}, "shortened reverse settles without a lingering window");
    t.aim(true, 11);
    t.step(11.588);
    expect(t.live(), "open until 590 ms");
    t.step(11.59);
    const TrayProgress full{1, 1, 1};
    expect(!t.live() && t.progress() == full, "all components reach open at 590 ms");
    expect(t.backdrop() == full, "idle backdrop matches the panel");
    t.aim(false, 12);
    t.step(12.05); sample(t, .8529, 1, .9924);
    t.step(12.10); sample(t, .5071, .98, .1980);
    t.step(12.20); sample(t, .0847, .0217, 0);
    t.step(12.389);
    expect(t.live(), "close until 390 ms");
    t.step(12.39);
    expect(!t.live() && t.progress() == TrayProgress{}, "complete closure at 390 ms");
    t.aim(true, 13);
    for (int i = 1; i <= 31; ++i) {
        const auto now = 13 + i * .029;
        t.step(now);
        const auto before = t.progress();
        t.aim(!t.opening(), now);
        expect(t.progress() == before && before.expand >= 0 && before.expand <= 1,
               "rapid direction changes preserve every visible value");
    }
    t.aim(true, 14, true);
    expect(!t.live() && t.progress() == full && !t.step(15), "reduce motion during a transition");
    t.aim(false, 16, true);
    expect(!t.live() && t.progress() == TrayProgress{}, "reduce motion close has no delayed frame");

    {
        TrayTransition cold;
        cold.aim_presented(true, 30.);
        cold.opening_presented(30.05662);
        cold.step(30.05662 + 1. / 120);
        expect(cold.progress().expand > 0 && cold.progress().expand < .005,
               "cold open begins with a single refresh after client presentation");
        cold.opening_presented(30.09);
        cold.step(30.15662);
        sample(cold, .3678, .9575, .0018);
        cold.aim_presented(false, 30.16);
        cold.step(30.21);
        cold.aim_presented(true, 30.22);
        auto reference = cold;
        cold.opening_presented(30.26);
        cold.step(30.28);
        reference.step(30.28);
        expect(cold.progress() == reference.progress(), "reopen retains the in-flight velocity and clock");
        cold.step(32);
        expect(!cold.live() && cold.progress() == full, "late wake settles after alignment");
        TrayTransition expired;
        expired.aim_presented(true, 40.);
        expired.opening_presented(40.8);
        expired.step(40.81);
        expect(!expired.live() && expired.progress() == full, "slow setup beyond the full duration does not restart");
        TrayTransition instant;
        instant.aim(true, 50., true);
        instant.opening_presented(50.10);
        expect(!instant.live() && instant.progress() == full, "reduced motion stays immediate on activation");
    }

    {
        TrayTransition first;
        first.aim_presented(true, 61.);
        first.prime_opening(60., 61.003);
        const auto early = first.progress();
        const auto cap = design::Flight(true, design::kClosed).at(.012);
        expect(close(early.expand, cap.extent) && early.expand >= .005 && early.expand < .008 &&
               early.opacity < .16 && early.content_opacity == 0,
               "slow preparation starts just as the shell releases the glyph, without text or glass");
        first.opening_presented(61.025, 61.003);
        first.step(61.031);
        expect(close(first.progress().expand, design::Flight(true, design::kClosed).at(.018).extent),
               "first draw cost is excluded without resetting early motion");
        const auto shown = first.progress();
        first.aim_presented(false, 61.032);
        first.step(61.042);
        const auto reversing = first.progress();
        first.aim_presented(true, 61.045);
        first.prime_opening(61., 61.046);
        expect(shown.expand > early.expand && first.progress() == reversing,
               "a rapid reopen preserves the last displayed closing pose");
        TrayTransition same;
        same.aim_presented(true, 62.);
        same.prime_opening(62., 62.);
        expect(same.progress() == TrayProgress{}, "zero setup time keeps the exact shell glyph");
    }

    constexpr Bounds negative{-1920, -600, 1920, 1080};
    expect(tray_edge({-1919, 450}, negative, {-1920, -600, 1920, 1128}) == TrayEdge::bottom,
           "an overflow icon beside the wall follows the reserved taskbar");
    for (const auto edge : {TrayEdge::bottom, TrayEdge::left, TrayEdge::top, TrayEdge::right}) {
        for (int dpi : {96, 120, 144, 192, 240, 288}) {
            const auto scale = dpi / 96.;
            const bool side = edge == TrayEdge::left || edge == TrayEdge::right;
            const bool positive = edge == TrayEdge::right || edge == TrayEdge::bottom;
            const Point icon{side ? (positive ? 24. : -1944.) : -1908., side ? -590. : (positive ? 504. : -624.)};
            const auto layout = tray_layout(icon, negative, 324 * scale, 148 * scale, 16 * scale, 16 * scale, dpi, edge);
            const auto& panel = layout.panel;
            expect(layout.has_symbol && layout.density == scale && tray_edge(icon, negative) == edge, "physical taskbar edge");
            const auto inset = 12 * scale;
            expect(close(panel.left, side && positive ? -inset - panel.width : -1920 + inset) &&
                   close(panel.top, !side && positive ? 480 - inset - panel.height : -600 + inset),
                   "the icon projection and all margins refer to the current monitor");
            expect(tray_pose(layout, full).clip == panel, "final frame equals the measured physical screen rectangle");
            const auto start = tray_pose(layout, TrayProgress{}).clip;
            expect(start.top >= negative.top - .01 && start.left >= negative.left - .01 &&
                   start.top + start.height <= negative.top + negative.height + .01 &&
                   start.left + start.width <= negative.left + negative.width + .01,
                   "the initial glass footprint is inside the work area on every taskbar edge");
            for (int hz : {60, 120, 144}) {
                TrayTransition opening;
                opening.aim(true, 0);
                double prior_weight = 1;
                int fading = 0;
                for (int i = 0; i < .59 * hz; ++i) {
                    opening.step(double(i) / hz);
                    const auto progress = opening.progress();
                    const double weight = tray_layer_weight(layout, progress);
                    expect(weight >= 0 && weight <= prior_weight, "handoff never covers the native panel again");
                    if (weight < 1) {
                        expect(tray_remaining(layout, progress) <= .44, "handoff never snaps a full pixel");
                        const auto rect = tray_pose(layout, progress).clip;
                        expect(progress.expand > .99 && progress.opacity == 1 && progress.content_opacity == 1 &&
                               std::abs(rect.left - panel.left) < 1 && std::abs(rect.top - panel.top) < 1 &&
                               std::abs(rect.left + rect.width - panel.left - panel.width) < 1 &&
                               std::abs(rect.top + rect.height - panel.top - panel.height) < 1,
                               "underlay stays hidden until all four edges are subpixel aligned");
                        if (weight > 0 && weight < prior_weight) ++fading;
                    }
                    prior_weight = weight;
                }
                expect(fading >= hz / 20 && prior_weight < .10 && tray_layer_weight(layout, full) == 0,
                       "multiple frames transfer the image before the final clock tick");
                const auto before = opening.progress();
                opening.aim(false, (std::ceil(.59 * hz) - 1) / hz);
                expect(opening.progress() == before, "late reversal preserves full subpixel placement");
            }
            expect(tray_layer_weight(layout, {1, 1, .8}) == 1 && tray_layer_weight(layout, {1, .8, 1}) == 1,
                   "a reversed flight cannot hand off incomplete material or text");
            {
                TrayTransition between;
                between.aim(true, 1.);
                between.step(1.130);
                const auto submitted = between.progress();
                between.aim_presented(false, 1.147);
                expect(between.progress() == submitted, "a reversal cannot include an unseen extra frame");
                between.step(1.157);
                expect(between.progress().expand > submitted.expand, "reversal keeps the displayed velocity");
            }
            const auto tiny = tray_layout(icon, {4, 5, 20, 1}, 410, 200, 0, 0, dpi, edge);
            expect(!tiny.has_symbol && tiny.panel.width >= 1 && tiny.panel.width <= 20 && tiny.panel.height == 1,
                   "clamped geometry and missing tray icon");

            const auto input = tray_input(layout, 61);
            const auto canvas = tray_projection_bounds(layout);
            const auto bands = tray_ink_bands(layout);
            const auto inside = [](const Bounds& box, Point pt, double margin) {
                return pt.x - margin >= box.left && pt.y - margin >= box.top &&
                       pt.x + margin <= box.left + box.width && pt.y + margin <= box.top + box.height;
            };
            expect(inside(bands.shell, icon, 7.5 * scale) &&
                   inside(bands.panel, {panel.left, panel.top}, 0) &&
                   inside(bands.panel, {panel.left + panel.width, panel.top + panel.height}, 0) &&
                   bands.shell.width * bands.shell.height + bands.panel.width * bands.panel.height ==
                       canvas.width * canvas.height, "icon and panel share a gapless projection across the taskbar");
            const auto& before = positive ? bands.panel : bands.shell;
            const auto& after = positive ? bands.shell : bands.panel;
            expect(side ? before.left + before.width == after.left : before.top + before.height == after.top,
                   "partial paths on opposite surfaces meet at one pixel edge");
            design::SignalLine line;
            line.reduce = true;
            for (const auto mark : {design::Mark::ok, design::Mark::busy, design::Mark::cut,
                                    design::Mark::none, design::Mark::idle}) {
                const design::TrayMark glyph{mark};
                line.aim(mark == design::Mark::none ? design::Break::none :
                         mark == design::Mark::cut ? design::Break::net :
                         mark == design::Mark::idle ? design::Break::vague : design::Break::ok, 0, false, false, false);
                const auto from = design::compose(design::kClosed, input, glyph, line);
                expect(close(from.socket.x * scale, icon.x + (glyph.dot_x - 8) * scale) &&
                       close(from.socket.y * scale, icon.y + (glyph.y() - 8) * scale), "the actual tray dot is the source");
                for (double e : {0., .005, .007, .05, .1, .17, .2, .25, .3, .5, .7799, .78, .90, .97, 1.}) {
                    const TrayProgress progress{e, 1, 1};
                    const auto scene = design::compose(progress.pose(), input, glyph, line);
                    const auto bounds = tray_pose(layout, progress);
                    expect(inside(canvas, {scene.socket.x * scale, scene.socket.y * scale},
                                  (scene.socket_radius + scene.ring_pen / 2) * scale) &&
                           std::all_of(scene.strand.begin(), scene.strand.end(), [&](design::Pt pt) {
                               return inside(canvas, {pt.x * scale, pt.y * scale}, scene.pen * scale / 2);
                           }), "the full socket and every stroke segment stay inside the backing bitmap");
                    if (e == .007) {
                        const auto shift = [](design::Pt a, design::Pt b) { return std::hypot(a.x - b.x, a.y - b.y); };
                        expect(shift(scene.socket, from.socket) < 1.5 &&
                               shift(scene.strand.front(), from.strand.front()) < 1.5,
                               "both ends begin within one pen width of the shell artwork");
                    }
                    expect(close(bounds.clip.left, scene.origin.x * scale) &&
                           close(bounds.clip.top, (scene.origin.y - 61 * scene.scale) * scale),
                           "mask, mouse projection and vector path share the same matrix");
                    if (e < .78) {
                        expect(scene.settle == 0, "stations wait for contact");
                        continue;
                    }
                    expect(close(scene.socket.x, scene.origin.x + line.xd() * scene.scale) &&
                           close(scene.socket.y, scene.origin.y + line.y * scene.scale),
                           "dot rides the panel at and after contact");
                    const auto tip = line.points().back();
                    expect(close(scene.strand.back().x, scene.origin.x + tip.x * scene.scale) &&
                           close(scene.strand.back().y, scene.origin.y + tip.y * scene.scale),
                           "independent loose endpoints do not merge into the socket");
                }
            }
        }
    }
}
}  // namespace szu::app::motion
