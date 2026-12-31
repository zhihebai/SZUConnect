#pragma once

#include "panel_motion.hpp"
#include "szu_motion.hpp"
#include "szu_design.hpp"
#include <optional>

namespace szu::app::motion {

// Matches the Win32 ABE_* values. Geometry is in physical screen pixels.
enum class TrayEdge : unsigned { left = 0, top = 1, right = 2, bottom = 3 };

inline TrayEdge tray_edge(Point icon, Bounds work) noexcept {
    const double left = icon.x - work.left, right = work.width - left;
    const double top = icon.y - work.top, bottom = work.height - top;
    if (std::min(left, right) < std::min(top, bottom)) return left < right ? TrayEdge::left : TrayEdge::right;
    return top < bottom ? TrayEdge::top : TrayEdge::bottom;
}

inline TrayEdge tray_edge(Point icon, Bounds work, Bounds monitor) noexcept {
    // An overflow icon can be closer to the side wall than to the taskbar.
    // Prefer the nearest reserved edge on this display when one exists.
    auto edge = tray_edge(icon, work);
    if (icon.x < work.left || icon.x > work.left + work.width ||
        icon.y < work.top || icon.y > work.top + work.height) return edge;
    double nearest = work.width + work.height + 1;
    const auto consider = [&](TrayEdge candidate, double reserved, double distance) {
        if (reserved > 0 && distance < nearest) {
            edge = candidate;
            nearest = distance;
        }
    };
    consider(TrayEdge::top, work.top - monitor.top, icon.y - work.top);
    consider(TrayEdge::bottom, monitor.top + monitor.height - work.top - work.height, work.top + work.height - icon.y);
    consider(TrayEdge::left, work.left - monitor.left, icon.x - work.left);
    consider(TrayEdge::right, monitor.left + monitor.width - work.left - work.width, work.left + work.width - icon.x);
    return edge;
}

struct TrayLayout {
    TrayEdge edge;
    Point origin;
    Bounds panel;
    bool has_symbol;
    Bounds work;
    double density = 1;
};

struct TrayProgress {
    double expand = 0, opacity = 0, content_opacity = 0;
    bool operator==(const TrayProgress&) const = default;
    design::Pose pose() const noexcept { return {expand, opacity, content_opacity}; }
};

struct TrayPose {
    Bounds clip;
    double scale;
};

inline TrayLayout tray_at_panel(Point icon, TrayEdge edge, Bounds panel, double dpi, bool symbol, Bounds work = {}) noexcept {
    return {edge, icon, panel, symbol, work, std::isfinite(dpi) && dpi > 0 ? dpi / 96 : 1};
}

inline TrayLayout tray_layout(Point icon, Bounds work, double panel_width, double panel_height,
                              double symbol_width, double symbol_height, double dpi, TrayEdge edge,
                              double inset_dip = design::size::panel_gap) noexcept {
    const auto scale = std::isfinite(dpi) && dpi > 0 ? dpi / 96 : 1;
    const auto gap = std::max(0., std::round(inset_dip * scale));
    const auto width = std::max(1., work.width), height = std::max(1., work.height);
    const auto mx = std::min(gap, std::floor((width - 1) / 2)), my = std::min(gap, std::floor((height - 1) / 2));
    const auto w = std::clamp(std::ceil(panel_width), 1., width - 2 * mx);
    const auto h = std::clamp(std::ceil(panel_height), 1., height - 2 * my);
    const double x = edge == TrayEdge::left ? mx : edge == TrayEdge::right ? width - mx - w
                     : std::clamp(std::round(icon.x - work.left - w / 2), mx, width - mx - w);
    const double y = edge == TrayEdge::top ? my : edge == TrayEdge::bottom ? height - my - h
                     : std::clamp(std::round(icon.y - work.top - h / 2), my, height - my - h);
    const bool symbol = symbol_width > 0 && symbol_height > 0 && symbol_width <= width && symbol_height <= height;
    return tray_at_panel(icon, edge, {work.left + x, work.top + y, w, h}, dpi, symbol, work);
}

inline design::Edge design_edge(TrayEdge edge) noexcept {
    switch (edge) {
        case TrayEdge::left: return design::Edge::left;
        case TrayEdge::right: return design::Edge::right;
        case TrayEdge::top: return design::Edge::top;
        case TrayEdge::bottom: return design::Edge::bottom;
    }
    return design::Edge::bottom;
}

inline design::FlightInput tray_input(const TrayLayout& layout, double line_top = 0) noexcept {
    const auto d = layout.density;
    const auto& p = layout.panel;
    const auto& work = layout.work;
    double room = 28;
    if (work.width > 0 && work.height > 0) {
        switch (layout.edge) {
            case TrayEdge::top: room = p.top - work.top; break;
            case TrayEdge::bottom: room = work.top + work.height - p.top - p.height; break;
            case TrayEdge::left: room = p.left - work.left; break;
            case TrayEdge::right: room = work.left + work.width - p.left - p.width; break;
        }
        room = std::clamp(room / d, 0., 28.);
    }
    return {p.left / d, p.top / d, p.width / d, p.height / d, layout.origin.x / d, layout.origin.y / d,
            line_top, design_edge(layout.edge), room};
}

inline TrayPose tray_pose(const TrayLayout& layout, const design::FlightFrame& frame) noexcept {
    const auto& p = layout.panel;
    const double s = frame.scale, d = layout.density;
    if (s >= 1) return {p, 1};
    return {{p.left * s + (frame.pivot_x * (1 - s) + frame.shift_x) * d,
             p.top * s + (frame.pivot_y * (1 - s) + frame.shift_y) * d,
             p.width * s, p.height * s}, s};
}

inline TrayPose tray_pose(const TrayLayout& layout, TrayProgress value) noexcept {
    return tray_pose(layout, design::panel_frame(value.pose(), tray_input(layout)));
}

// The glass stops at the work area. The stroke and socket need the entire
// corridor back to the icon, including the part over the taskbar.
inline Bounds tray_projection_bounds(const TrayLayout& layout) noexcept {
    const auto& p = layout.panel;
    const double shadow = std::ceil(8 * layout.density);
    double x = p.left - shadow, y = p.top - shadow;
    double right = p.left + p.width + shadow, bottom = p.top + p.height + shadow;
    if (layout.has_symbol) {
        const double pad = std::ceil(32 * layout.density);
        x = std::min(x, layout.origin.x - pad);
        y = std::min(y, layout.origin.y - pad);
        right = std::max(right, layout.origin.x + pad);
        bottom = std::max(bottom, layout.origin.y + pad);
    }
    return {std::floor(x), std::floor(y), std::ceil(right) - std::floor(x), std::ceil(bottom) - std::floor(y)};
}

// Split the same path at the physical taskbar edge when Windows and the
// app use opposite themes. Both clips must share the exact same pixel edge.
struct TrayInkBands { Bounds shell, panel; };
inline TrayInkBands tray_ink_bands(const TrayLayout& layout) noexcept {
    const auto all = tray_projection_bounds(layout);
    const auto& w = layout.work;
    if (w.width <= 0 || w.height <= 0) return {{}, all};
    const bool side = layout.edge == TrayEdge::left || layout.edge == TrayEdge::right;
    const bool after = layout.edge == TrayEdge::right || layout.edge == TrayEdge::bottom;
    const double end = side ? all.left + all.width : all.top + all.height;
    const double start = side ? all.left : all.top;
    const double edge = side ? w.left + (after ? w.width : 0) : w.top + (after ? w.height : 0);
    const double split = std::clamp(std::round(edge), start, end);
    const Bounds first = side ? Bounds{start, all.top, split - start, all.height}
                              : Bounds{all.left, start, all.width, split - start};
    const Bounds last = side ? Bounds{split, all.top, end - split, all.height}
                             : Bounds{all.left, split, all.width, end - split};
    return after ? TrayInkBands{last, first} : TrayInkBands{first, last};
}

// Largest remaining screen-space offset of any edge, in physical pixels.
inline double tray_remaining(const TrayLayout& layout, TrayProgress value) noexcept {
    const auto& panel = layout.panel;
    const auto rect = tray_pose(layout, value).clip;
    return std::max({std::abs(rect.left - panel.left), std::abs(rect.top - panel.top),
        std::abs(rect.left + rect.width - panel.left - panel.width),
        std::abs(rect.top + rect.height - panel.top - panel.height)});
}

inline double tray_layer_weight(const TrayLayout& layout, TrayProgress value) noexcept {
    if (value.expand < .97 || value.opacity < 1 || value.content_opacity < 1) return 1;
    // Move the text to the native client only within half a physical pixel.
    return design::ease(std::pow(tray_remaining(layout, value) / .44, 2. / 3.), 0, 1);
}

class TrayTransition {
public:
    void aim_presented(bool open, double now) noexcept {
        if (flight_ && open_ != open && std::isfinite(now) && now >= last_) {
            // Turn from the last submitted frame, even when a click fell between refreshes.
            flight_ = flight_->reversed(last_ - start_);
            start_ = last_ = now;
            open_ = open;
            if (value_ == target()) finish();
        } else aim(open, now);
    }
    bool aim(bool open, double now, bool reduced = false) noexcept {
        const auto previous = value_;
        step(now);
        if (open_ != open) {
            open_ = open;
            if (flight_) flight_ = flight_->reversed(last_ - start_);
            else flight_.emplace(open, value_.pose());
            start_ = last_;
            if (value_ == target()) finish();
        }
        if (reduced || !std::isfinite(now)) finish();
        return previous != value_;
    }
    // Stay in the glyph-only part of the curve even after a stalled launch.
    void prime_opening(double requested, double now) noexcept {
        if (!flight_ || !open_ || last_ != start_ || value_ != TrayProgress{} ||
            !std::isfinite(requested) || !std::isfinite(now) || requested >= now || now < last_) return;
        // A long cold start must not consume the first few pixels of the
        // flight. At 12 ms the shell has just yielded its glyph (extent .005).
        start_ = now - std::min(.012, now - requested);
        step(now);
    }
    // Keep the submitted pose and its velocity, excluding first-layer setup.
    void opening_presented(double now, std::optional<double> sampled = std::nullopt) noexcept {
        if (!flight_ || !open_ || !std::isfinite(now) || now <= last_ || now - start_ >= flight_->duration) return;
        if (sampled ? last_ != *sampled : (last_ != start_ || value_ != TrayProgress{})) return;
        start_ += now - last_;
        last_ = now;
    }
    bool step(double now) noexcept {
        if (!std::isfinite(now) || now < last_) return false;
        last_ = now;
        if (!flight_) return false;
        const auto previous = value_;
        if (now - start_ + 1e-9 >= flight_->duration) {
            finish();
        } else {
            const auto pose = flight_->at(now - start_);
            value_ = {pose.extent, pose.opacity, pose.content};
        }
        return previous != value_;
    }
    // Window geometry reaches the compositor later than layered pixels.
    // Sample the same curve a fraction of a refresh ahead, without advancing
    // the visible animation, its reversal origin or its hit-test coordinates.
    TrayProgress backdrop() const noexcept {
        if (!flight_) return value_;
        const auto pose = flight_->at(last_ - start_ + .007);
        return {pose.extent, pose.opacity, pose.content};
    }
    bool opening() const noexcept { return open_; }
    bool live() const noexcept { return flight_.has_value(); }
    void finish() noexcept { value_ = target(); flight_.reset(); }
    TrayProgress progress() const noexcept { return value_; }

private:
    TrayProgress target() const noexcept { return open_ ? TrayProgress{1, 1, 1} : TrayProgress{}; }
    std::optional<design::Flight> flight_;
    TrayProgress value_;
    double last_ = 0, start_ = 0;
    bool open_ = false;
};

}  // namespace szu::app::motion
