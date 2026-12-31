// Pure C++20 geometry and timing. No window, timer or engine ownership.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace szu::app::motion {

// A 16 ms request can take two ticks on the default Windows timer.
inline constexpr unsigned frame_interval_ms = 15;

inline double unit(double x) noexcept { return std::clamp(x, 0.0, 1.0); }
inline double mix(double a, double b, double p) noexcept { return a + (b - a) * p; }
inline double frame_delta(double seconds) noexcept {
    return std::isfinite(seconds) ? std::clamp(seconds, 0.001, 0.032) : 0.001;
}

struct Point {
    double x = 0, y = 0;
    bool operator==(const Point&) const = default;
};

enum class Ink { ink, faint, green, orange, red, tray };
struct Stroke {
    Ink ink;
    double opacity = 1, width = 1.5, dot_spacing = 0;
    double scale_y = 1; // Tray only. Scale path *and* pen about local y = 8.
};

enum class Verb { line, cubic, quadratic };
struct Segment {
    Verb verb;
    Point to, control1{}, control2{};
};
enum class Kind { path, disk, ring };
struct Shape {
    Kind kind;
    Stroke paint;
    Point origin;
    double radius = 0;
    std::size_t first = 0, count = 0;
};

// Retain vector capacity across frames. Draw shapes in insertion order.
// A path is open. The indices stay valid even if the buffers reallocate.
struct Drawing {
    std::vector<Shape> shapes;
    std::vector<Segment> segments;
    void clear() { shapes.clear(); segments.clear(); }
    void begin(Point p, Stroke pen) {
        shapes.push_back({Kind::path, pen, p, 0, segments.size(), 0});
    }
    void line(Point p) {
        segments.push_back({Verb::line, p});
        ++shapes.back().count;
    }
    void cubic(Point c1, Point c2, Point to) {
        segments.push_back({Verb::cubic, to, c1, c2});
        ++shapes.back().count;
    }
    void quadratic(Point control, Point to) {
        segments.push_back({Verb::quadratic, to, control});
        ++shapes.back().count;
    }
    void segment(Point p, Point q, Stroke pen) { begin(p, pen); line(q); }
    void circle(Point p, double r, Stroke pen, bool ring = false) {
        if (r > 0 && pen.opacity > 0) shapes.push_back({ring ? Kind::ring : Kind::disk, pen, p, r});
    }
};

struct Curve {
    double x1, y1, x2, y2;
    double operator()(double u) const noexcept {
        if (u <= 0 || u >= 1) return unit(u);
        auto cubic = [](double t, double a, double b) {
            const double n = 1 - t;
            return 3 * n * n * t * a + 3 * n * t * t * b + t * t * t;
        };
        double low = 0, high = 1;
        for (int i = 0; i < 16; ++i) {
            const auto t = (low + high) * 0.5;
            if (cubic(t, x1, x2) < u) low = t;
            else high = t;
        }
        return cubic((low + high) * 0.5, y1, y2);
    }
};
inline constexpr Curve move_curve{0.32, 0.72, 0, 1};
inline constexpr Curve resize_curve{0.30, 0.23, 0.28, 1};
inline constexpr Curve fade_curve{0, 0, 0.58, 1};
inline constexpr Curve endpoint_curve{0.25, 0.1, 0.25, 1};

// A ticket represents one outstanding request on the UI thread. Do not issue
// a second OS request if arm() returns nullopt. Cancel the OS source on stop.
// A stale callback from an earlier window/generation cannot consume a new one.
class FrameClock {
public:
    using Ticket = std::uint64_t;
    std::optional<Ticket> arm(double now) noexcept {
        if (pending_ || !std::isfinite(now)) return std::nullopt;
        if (!last_) last_ = now;
        pending_ = ++serial_;
        return pending_;
    }
    std::optional<double> consume(Ticket ticket, double now) noexcept {
        if (!pending_ || ticket != *pending_) return std::nullopt;
        pending_.reset();
        const double t = std::isfinite(now) ? (std::max)(now, *last_) : *last_;
        const double dt = t - *last_;
        last_ = t;
        return dt;
    }
    bool pending() const noexcept { return pending_.has_value(); }
    void stop() noexcept { pending_.reset(); last_.reset(); }
private:
    Ticket serial_ = 0;
    std::optional<Ticket> pending_;
    std::optional<double> last_;
};

struct Bounds {
    double left = 0, top = 0, width = 0, height = 0;
    bool operator==(const Bounds&) const = default;
};

// Absolute pointer coordinates in the same DIP basis throughout a drag.
// The host supplies the title bar's measured increment.
struct PanelPull {
    Point origin;
    Bounds initial;
    struct Placement { Bounds frame; bool detached; };
    Placement update(Point pointer, bool detached, double titlebar_height) const noexcept {
        const double dx = pointer.x - origin.x, dy = pointer.y - origin.y;
        const double distance = std::hypot(dx, dy);
        const bool separate = detached || distance >= 18;
        const double t = unit(distance / 18);
        const double factor = detached ? 1 : 0.4 + 0.6 * t * t * (3 - 2 * t);
        Bounds frame = initial;
        frame.left += std::round(dx * factor);
        frame.top += std::round(dy * factor);
        if (separate) {
            frame.top -= titlebar_height;
            frame.height += titlebar_height;
        }
        return {frame, separate};
    }
};

// Coordinates are top-down DIPs. The transient reveal offset never feeds
// back into the layout anchor. Layout first, then present its measured bounds.
class WindowMotion {
public:
    static constexpr double panel_duration = 0.34, pane_duration = 0.28;
    static constexpr double attached_duration = 0.16, detached_duration = 0.20;
    void show(Bounds initial, bool attached, bool reduced) noexcept {
        from_ = current_ = target_ = initial;
        elapsed_ = duration_ = reveal_age_ = 0;
        attached_ = attached;
        reduced_ = reduced;
        reveal_ = reduced ? 1 : 0;
    }
    void set_reduced(bool reduced) noexcept {
        reduced_ = reduced;
        if (reduced) settle();
    }
    void resize(Bounds next, double duration = panel_duration) noexcept {
        if (reduced_) duration = 0;
        if (next == target_ && duration > 0) return;
        if (duration_ > 0 && next == from_ && target_.height != next.height) {
            const double fraction = std::abs((current_.height - next.height) / (target_.height - next.height));
            duration *= std::clamp(fraction, 0.4, 1.0);
        }
        from_ = current_;
        target_ = next;
        elapsed_ = 0;
        duration_ = current_ != next && duration > 0 ? duration : 0;
        if (duration_ == 0) current_ = next;
    }
    void settle() noexcept {
        current_ = from_ = target_;
        duration_ = 0;
        reveal_ = 1;
    }
    void finish_reveal() noexcept { reveal_ = 1; }
    bool resizing() const noexcept { return duration_ > 0; }
    bool live() const noexcept { return resizing() || reveal_ < 1; }
    void step(double delta) noexcept {
        const double dt = std::isfinite(delta) ? (std::max)(0.0, delta) : 0;
        if (reveal_ < 1) {
            reveal_age_ += dt;
            reveal_ = attached_ ? fade_curve(reveal_age_ / attached_duration)
                                : move_curve(reveal_age_ / detached_duration);
        }
        if (duration_ <= 0) return;
        elapsed_ += elapsed_ > 0 ? dt : frame_delta(dt);
        if (elapsed_ >= duration_) { current_ = target_; duration_ = 0; return; }
        const double f = resize_curve(elapsed_ / duration_);
        auto value = [f](double a, double b) { return std::round(mix(a, b, f)); };
        current_ = {value(from_.left, target_.left), value(from_.top, target_.top),
                    value(from_.width, target_.width), value(from_.height, target_.height)};
    }
    Bounds bounds() const noexcept { return current_; }
    double alpha() const noexcept { return reveal_; }
    double scale() const noexcept { return attached_ ? 1 : mix(0.96, 1, reveal_); }
    double offset_y() const noexcept { return attached_ ? -std::round(5 * (1 - reveal_)) : 0; }
private:
    Bounds from_{}, current_{}, target_{};
    bool attached_ = false, reduced_ = false;
    double elapsed_ = 0, duration_ = 0, reveal_age_ = 0, reveal_ = 1;
};

enum class Symbol { connected, active, cut, disconnected, unknown };

struct Wave {
    static constexpr int half_cycle = 42;
    static constexpr double rise_duration = 0.12, fall_duration = 0.18;
    double amplitude = 0, thickness = 1;
    bool operator==(const Wave&) const = default;
    static int index(double age) noexcept {
        const double p = std::fmod((std::max)(0.0, age), 0.7) / 0.7;
        return static_cast<int>(std::round((1 - std::abs(2 * p - 1)) * half_cycle));
    }
    static Wave shape(int i) noexcept {
        const double s = 1 - 2.0 * i / half_cycle;
        return {2.6 * s, (std::max)(0.45, std::abs(s))};
    }
    Wave starting(Wave prior, double age) const noexcept {
        const double f = fade_curve(age / rise_duration);
        if (f == 1) return *this;
        return {mix(prior.amplitude, amplitude, f), mix(prior.thickness, thickness, f)};
    }
    Wave settling(double age) const noexcept {
        const double f = 1 - fade_curve(age / fall_duration);
        return {amplitude * f, 1 + (thickness - 1) * f};
    }
};

// Pass false for animation if the shell icon isn't being shown, if the
// panel is hidden or if system motion is reduced. No system calls here.
class TrayMotion {
public:
    void aim(Symbol next, bool animate) noexcept {
        if (next == target_ && animate == animate_) return;
        const Symbol prior = target_;
        target_ = next;
        animate_ = animate;
        from_ = wave_;
        age_ = 0;
        settling_ = animate && prior == Symbol::active && next == Symbol::connected && from_ != Wave{};
        if (!animate || (next != Symbol::active && !settling_))
            wave_ = next == Symbol::active ? Wave::shape(0) : Wave{};
    }
    bool live() const noexcept { return animate_ && (target_ == Symbol::active || settling_); }
    bool step(double elapsed_seconds) noexcept {
        if (!live()) return false;
        const Wave prior = wave_;
        const bool settling = settling_;
        if (settling_) {
            age_ += frame_delta(elapsed_seconds);
            wave_ = from_.settling(age_);
            if (wave_ == Wave{}) settling_ = false;
        } else {
            // Sample the cycle at wall elapsed time on a throttled shell icon.
            if (std::isfinite(elapsed_seconds) && elapsed_seconds > 0) age_ += elapsed_seconds;
            const int i = Wave::index(age_ - Wave::rise_duration);
            wave_ = Wave::shape(i).starting(from_, age_);
        }
        return wave_ != prior || settling_ != settling;
    }
    Wave wave() const noexcept { return wave_; }
    Symbol symbol() const noexcept { return settling_ ? Symbol::active : target_; }
    void draw(Drawing& out) const {
        out.clear();
        const auto id = symbol();
        const bool joined = id == Symbol::connected || id == Symbol::active;
        const double y = joined ? 8 : 6.3;
        out.begin({1.5, y}, {Ink::tray, 1, 1.6, 0, id == Symbol::active ? wave_.thickness : 1});
        switch (id) {
        case Symbol::connected: out.line({14, 8}); break;
        case Symbol::active: {
            const auto a = wave_.amplitude / wave_.thickness;
            out.cubic({3.5, 8}, {3.5, 8 - a}, {5.6, 8 - a});
            out.cubic({7.7, 8 - a}, {7.7, 8 + a}, {9.8, 8 + a});
            out.cubic({11.9, 8 + a}, {11.9, 8}, {14, 8});
            break;
        }
        case Symbol::disconnected:
            out.cubic({3.7, y}, {4.8, 7.5}, {5, 10.9}); break;
        case Symbol::cut:
        case Symbol::unknown:
            out.line({6, y});
            out.cubic({9.3, y}, {11, 7.8}, {11.3, 12.1}); break;
        }
        out.circle({17.6, y}, joined ? 2.7 : 2.2, {Ink::tray, 1, 1.4}, !joined);
    }
private:
    Symbol target_ = Symbol::unknown;
    bool animate_ = false, settling_ = false;
    Wave wave_{}, from_{};
    double age_ = 0;
};

} // namespace szu::app::motion
