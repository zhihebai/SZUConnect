// Visual input only. No connectivity decision, command dispatch, or I/O.
#pragma once
#include "panel_motion.hpp"
#include "szu_design.hpp"
#include <array>
#include <memory>
#include <numbers>
#include <span>

namespace szu::app::motion {

enum class Position { connected, network, campus, uncertain, disconnected };
enum class Tone { normal, warning, danger, inactive };
using Id = std::uint64_t; // Ephemeral key into the host's existing view model.
struct Gap { Id id; double first, last; };

struct Timeline {
    std::vector<Gap> gaps; // Ascending fractions from the host, in [0, 1].
    std::vector<double> samples;
    std::optional<Id> hit(double x, double width) const noexcept {
        const double range = (std::max)(0.0, width - design::size::history_spare);
        std::optional<Id> id;
        double best_edge = 0, best_center = 0;
        for (const auto& g : gaps) {
            const double first = design::size::history_left + g.first * range, last = design::size::history_left + g.last * range;
            const double center = std::abs((first + last) / 2 - x);
            if (!(center < (std::max)(12.0, (last - first) / 2 + 3))) continue;
            const double edge = (std::max)(0.0, (std::max)(first - x, x - last));
            if (!id || edge < best_edge || (edge == best_edge && center <= best_center)) {
                id = g.id;
                best_edge = edge;
                best_center = center;
            }
        }
        return id;
    }
    std::optional<std::size_t> nearest(double x, double width) const noexcept {
        if (samples.empty()) return std::nullopt;
        const double f = (x - design::size::history_left) / (std::max)(1.0, width - design::size::history_spare);
        const auto it = std::lower_bound(samples.begin(), samples.end(), f);
        const auto i = static_cast<std::size_t>(it - samples.begin());
        return i > 0 && (i == samples.size() || f - samples[i - 1] < samples[i] - f) ? i - 1 : i;
    }
};

struct LineInput {
    Position position = Position::network;
    Tone tone = Tone::inactive;
    double lift = 0.5, width = 300;
    bool busy = false, probing = false, visible = true, reduce = false;
    Id attachment = 0, release = 0;
    std::optional<Id> result; // Only when a fresh, displayable result exists.
    std::shared_ptr<const Timeline> history; // Null = live. Empty timeline = history.
    std::optional<Id> selected;
    std::optional<double> marker;
    double cursor = 0, pull = 0, released_pull = 0;
    bool details = false;
    int station = -1;
    bool operator==(const LineInput&) const = default;
    static double hover(double y) noexcept {
        return std::abs(y - 20) < 24 ? std::clamp((y - 20) * 0.3, -4.5, 4.5) : 0;
    }
    static double drag(double dy) noexcept { return std::clamp(dy * 0.9, -17.0, 17.0); }
    static double press(double dy) noexcept {
        return drag(dy) + 4.5 * (std::max)(0.0, 1 - std::abs(dy) / 8);
    }
};

struct Spring {
    double value, speed, target, stiffness, damping;
    Spring(double x, double k, double c) noexcept
        : value(x), speed(0), target(x), stiffness(k), damping(c) {}
    bool live() const noexcept { return std::abs(target - value) > 0.0015 || std::abs(speed) > 0.01; }
    void start(double x) noexcept { value = x; speed = 0; }
    void settle() noexcept { start(target); }
    void step(double dt) noexcept {
        if (live()) {
            for (int i = 0; i < 2; ++i) {
                const double a = (target - value) * stiffness - speed * damping;
                speed += a * dt / 2;
                value += speed * dt / 2;
            }
        }
        if (!live()) settle();
    }
};

struct Pulse {
    enum class Trigger { touch, sample, contact };
    double strength = 0, direction = 1, attack = 0.065, age = 0;
    bool waiting = false;
    Pulse() = default;
    Pulse(double amount, Trigger trigger, double pull = 0) noexcept
        : strength(amount), waiting(trigger == Trigger::contact) {
        const bool stretched = std::abs(pull) > 3;
        direction = stretched && pull > 0 ? -1 : 1;
        if (trigger == Trigger::touch) attack = stretched ? 0.055 : 0.085;
        if (trigger == Trigger::contact) attack = 0.045;
    }
    void step(double dt, bool joined) noexcept {
        if (waiting && !joined) return;
        waiting = false;
        age += dt;
    }
    double phase() const noexcept { return (std::max)(0.0, age - attack); }
    double amplitude() const noexcept {
        if (waiting) return 0;
        const double t = (std::min)(1.0, age / attack);
        return direction * strength * t * t * (3 - 2 * t) * std::exp(-4.2 * phase());
    }
};

struct Pose {
    Spring bend{0, 120, 20}, lift{1, 130, 13}, sag{0, 120, 16};
    Spring nodes{0, 160, 24}, reach{150, 145, 20}, middle{0, 160, 24};
    Spring past{0, 150, 24}, hover{0, 420, 15}, sweep{0, 240, 30};
    double elapsed = 0, endpoint = 0;
};

class LinkMotion {
public:
    bool shows_loose_tip() const noexcept { return p_.lift.value < 0.97 && p_.sag.value < 0.5; }
    const Pose& pose() const noexcept { return p_; }
    std::span<const Pulse> pulses() const noexcept { return {waves_.data(), count_}; }
    std::span<const Gap> gaps() const noexcept {
        if (history_) return history_->gaps;
        return {};
    }
    bool busy() const noexcept { return in_ && in_->busy && !in_->history && !in_->reduce; }
    bool live() const noexcept {
        if (!in_ || !in_->visible || in_->reduce) return false;
        return busy() || count_ || p_.endpoint != end_target_ || p_.bend.live() || p_.lift.live()
            || p_.sag.live() || p_.nodes.live() || p_.reach.live() || p_.middle.live()
            || p_.past.live() || p_.hover.live() || p_.sweep.live();
    }

    // Return true if the input changed. Redraw on true even if live() is
    // false, e.g. for a static selection or a reduced-motion state change.
    bool aim(const LineInput& next) noexcept {
        if (in_ && *in_ == next) return false;
        const auto previous = in_;
        const bool changed = previous && previous->attachment != next.attachment;
        if (changed) count_ = 0;
        in_ = next;
        p_.sweep.target = busy() ? 1 : 0;
        const auto at = next.position;
        if (at != Position::connected) {
            p_.bend.target = at == Position::disconnected ? 4 :
                at == Position::campus ? std::round(next.width / 2) : 30;
            if (p_.lift.target == 1 && p_.lift.value >= 1 && p_.sag.value <= 0) p_.bend.settle();
        }
        p_.reach.target = at == Position::disconnected ? 66 : 150;
        p_.middle.target = at == Position::network || at == Position::campus ? 1 : 0;
        p_.lift.target = next.lift;
        p_.sag.target = at == Position::uncertain ? 1 : 0;
        p_.nodes.target = at == Position::connected || at == Position::disconnected ? 0 : 1;
        p_.past.target = next.history ? 1 : 0;
        if (next.history) history_ = next.history;
        p_.hover.target = !next.history && next.visible && !next.reduce ? next.pull : 0;
        const double end = next.tone == Tone::normal ? 1 : 0;
        if (end != end_target_) { end_start_ = p_.endpoint; end_age_ = 0; end_target_ = end; }
        if (!previous || !previous->visible || !next.visible || next.reduce) {
            settle();
            return true;
        }
        const bool landing = at == Position::connected && next.lift >= 1 && !next.history;
        if (!landing) discard([](const Pulse& w) { return w.waiting; });
        if (next.history) return true;
        if (next.release != previous->release) {
            const double travel = std::abs(next.released_pull) > std::abs(p_.hover.value)
                ? next.released_pull : p_.hover.value;
            pluck({(std::min)(12.0, 4 + std::abs(travel) * 0.45), Pulse::Trigger::touch, travel});
        } else if (landing) {
            if (changed || previous->position != Position::connected)
                pluck({9, Pulse::Trigger::contact});
            else if (next.probing && !previous->probing && !previous->busy)
                pluck({6, Pulse::Trigger::sample});
            else if (next.result && next.result != previous->result && (!count_ || waves_[count_ - 1].age > 0.35))
                pluck({3, Pulse::Trigger::sample});
        }
        return true;
    }

    void reveal() noexcept {
        if (!in_ || !in_->visible || in_->reduce) return;
        if (in_->position != Position::connected) {
            p_.lift.start(1); p_.sag.start(0); p_.nodes.start(0); p_.middle.start(0);
        }
        if (!gaps().empty()) p_.past.start(0);
        else if (!in_->history && in_->probing && in_->position == Position::connected && !count_)
            pluck({6, Pulse::Trigger::sample});
    }
    void settle() noexcept {
        for (auto* spring : springs()) spring->settle();
        p_.endpoint = end_target_;
        count_ = 0;
        if (p_.past.target == 0) history_.reset();
    }
    bool step(double seconds) noexcept {
        if (!live()) return false;
        const auto dt = frame_delta(seconds);
        p_.elapsed += dt;
        for (auto* spring : springs()) spring->step(dt);
        if (p_.lift.target == 1 && p_.lift.value > 1) p_.lift.settle();
        if (p_.sag.target == 0 && p_.sag.value < 0) p_.sag.settle();
        const bool joined = p_.lift.value >= 1 && p_.sag.value <= 0;
        for (std::size_t i = 0; i < count_; ++i) waves_[i].step(dt, joined);
        discard([](const Pulse& w) {
            return !w.waiting && (w.age >= 1.5 || (w.phase() > 0 && std::abs(w.amplitude()) < 0.04));
        });
        if (p_.endpoint != end_target_) {
            end_age_ += dt;
            p_.endpoint = end_age_ >= 0.2 ? end_target_ : mix(end_start_, end_target_, endpoint_curve(end_age_ / 0.2));
        }
        if (p_.past.target == 0 && p_.past.value <= 0.01) history_.reset();
        return true; // Include the final settled frame. Use live() to rearm.
    }

    void draw(Drawing& out) const;
    Point trace(Drawing& out, double end, double opacity) const;

private:
    std::array<Spring*, 9> springs() noexcept {
        return {&p_.reach, &p_.middle, &p_.sweep, &p_.bend, &p_.lift, &p_.sag, &p_.nodes, &p_.past, &p_.hover};
    }
    void pluck(Pulse wave) noexcept {
        if (count_ == waves_.size()) {
            for (std::size_t i = 1; i < count_; ++i) waves_[i - 1] = waves_[i];
            --count_;
        }
        waves_[count_++] = wave;
    }
    template<typename Predicate>
    void discard(Predicate remove) noexcept {
        std::size_t kept = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            if (!remove(waves_[i])) waves_[kept++] = waves_[i];
        }
        count_ = kept;
    }

    Pose p_;
    std::array<Pulse, 4> waves_{};
    std::size_t count_ = 0;
    std::optional<LineInput> in_;
    std::shared_ptr<const Timeline> history_;
    double end_start_ = 0, end_target_ = 0, end_age_ = 0;
};

// One cubic when the displacement is zero. Only a moving wave, pointer pull
// or partially suppressed trace needs sampled points, about one per 5 DIPs.
inline Point LinkMotion::trace(Drawing& out, double end, double opacity) const {
    const Stroke pen{Ink::ink, opacity};
    const double a = std::clamp(p_.bend.value, 0.0, end - 8);
    const double span = end - a;
    const double length = (std::min)(span, p_.reach.value);
    const double u = (std::min)(1.0, p_.lift.value);
    const double h = (std::max)(0.0, u);
    const Point c1{a + mix(length * 0.32, span / 3, h), 20 + 0.5 * (1 - u)};
    const Point c2{a + mix(length * 0.47, span * 2 / 3, h), 20 + 5 * (1 - u)};
    const Point c3{mix(a + length * 0.5, end - 5, h), 20 + (std::min)(27.0, length * 0.3) * (1 - u)};
    const auto pending = std::all_of(pulses().begin(), pulses().end(), [](const Pulse& w) { return w.waiting; });
    if (pending && p_.hover.value == 0 && p_.sweep.value == 0 && p_.sag.value == 0) {
        out.begin({0, 20}, pen);
        out.line({a, 20});
        out.cubic(c1, c2, c3);
        return c3;
    }
    auto cubic = [&](double t) {
        const double m = 1 - t;
        const double w0 = m * m * m, w1 = 3 * m * m * t, w2 = 3 * m * t * t, w3 = t * t * t;
        return Point{a * w0 + c1.x * w1 + c2.x * w2 + c3.x * w3,
                     20 * w0 + c1.y * w1 + c2.y * w2 + c3.y * w3};
    };
    const double cut = 1 - unit(p_.sag.value);
    const double total = (std::max)(1.0, cut > 0.02 ? cubic(cut).x : a);
    const double cursor = in_ ? in_->cursor : 0;
    const double sweep = 1.5 * p_.sweep.value;
    double first = 0, second = 0, third = 0;
    for (const auto& wave : pulses()) {
        const double t = wave.phase(), amp = wave.amplitude();
        first += amp * std::cos(38 * t);
        second += 0.45 * amp * std::cos(71 * t);
        third += 0.2 * amp * std::cos(150 * t) * std::exp(-5 * t);
    }
    const double gain = (std::min)(1.0, 16 / (std::max)(1.0, std::abs(first) + std::abs(second) + std::abs(third)));
    Point tip;
    auto add = [&](Point p) {
        const double s = unit(p.x / total);
        const double phase = std::numbers::pi * s;
        const double envelope = std::sin(phase);
        double d = 0;
        if (count_) d = gain * (first * envelope + second * std::sin(2 * phase + 0.6) + third * std::sin(5 * phase));
        if (sweep > 0) d += sweep * std::sin(2 * std::numbers::pi * (2.4 * s - 1.55 * p_.elapsed)) * envelope;
        if (p_.hover.value != 0) {
            const double distance = (p.x - cursor) / 46;
            d += p_.hover.value * std::exp(-distance * distance) * envelope * h;
        }
        tip = {p.x, p.y + d};
        if (p.x == 0) {
            if (out.shapes.empty() || out.shapes.back().kind != Kind::path || out.shapes.back().count != 0)
                out.begin(tip, pen);
            else out.shapes.back().origin = tip;
        }
        else out.line(tip);
    };
    const int steps = (std::max)(2, static_cast<int>(std::round(a / 5)));
    for (int i = 0; i <= steps; ++i) add({a * i / steps, 20});
    if (cut > 0.02) {
        const int samples = (std::max)(40, static_cast<int>(std::ceil(span / 5)));
        for (int i = 1; i <= samples; ++i) add(cubic(static_cast<double>(i) / samples * cut));
    }
    return tip;
}

inline void LinkMotion::draw(Drawing& out) const {
    out.clear();
    if (!in_ || !in_->visible || in_->width <= 0) return;
    const auto& input = *in_;
    const double end = (std::max)(50.0, input.width - 22);
    const double past = p_.past.value;
    const double history = gaps().empty() ? 0 : unit(past);
    if (history > 0) {
        double start = 0;
        const double range = end - 18;
        for (const auto& gap : gaps()) {
            const double x = 6 + (gap.first + gap.last) * range / 2;
            const double half = (std::max)(3.5, (gap.last - gap.first) * range / 2 + 3) * past;
            if (start < x - half) out.segment({start, 20}, {x - half, 20}, {Ink::ink, history});
            const double height = gap.id == input.selected ? 6 : 3.5;
            const double opacity = !input.selected || gap.id == input.selected ? 1 : 0.55;
            out.segment({x, 20 - height}, {x, 20 + height}, {Ink::orange, history * opacity, 1.6});
            start = (std::max)(start, x + half);
        }
        if (start < end - 5) out.segment({start, 20}, {end - 5, 20}, {Ink::ink, history});
    }
    if (history < 1) {
        const double alpha = 1 - history;
        const Point tip = trace(out, end, alpha);
        if (shows_loose_tip()) {
            const Ink tint = input.tone == Tone::danger ? Ink::red :
                input.tone == Tone::inactive ? Ink::ink : Ink::orange;
            out.circle(tip, 2.8, {tint, alpha});
        }
        const double sag = p_.sag.value;
        if (sag > 0.02) {
            out.begin({30, 20}, {Ink::faint, unit(sag) * alpha, 1.8, 6});
            out.quadratic({(30 + end) / 2, 20 + 30 * sag}, {end - 6, 20});
        }
        out.circle({30, 20}, 3 * p_.nodes.value, {Ink::ink, alpha});
        const bool ring = input.position == Position::network;
        out.circle({std::round(input.width / 2), 20}, 3 * p_.middle.value,
                   {ring ? Ink::faint : Ink::ink, alpha}, ring);
    }
    if (input.marker && input.history) {
        const double x = 6 + *input.marker * (end - 18);
        out.segment({x, 7}, {x, 33}, {Ink::faint, 1, 1});
    }
    const Point socket{end, 20};
    out.circle(socket, 4.2, {Ink::faint, 1 - p_.endpoint}, true);
    out.circle(socket, 4.2, {Ink::green, p_.endpoint});
    out.circle(socket, 4.2, {Ink::green, p_.endpoint}, true);
}

} // namespace szu::app::motion
