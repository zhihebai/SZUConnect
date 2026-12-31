#include "compact_motion.hpp"
#include "szu_kit.hpp"

#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <span>
#include <utility>
#include <vector>

namespace szu::app {
namespace {

D2D1_COLOR_F color_of(motion::Stroke stroke, const SignalColors& colors) {
    auto color = colors.ink;
    switch (stroke.ink) {
        case motion::Ink::ink:
        case motion::Ink::tray: break;
        case motion::Ink::faint: color = colors.faint; break;
        case motion::Ink::green: color = colors.green; break;
        case motion::Ink::orange: color = colors.orange; break;
        case motion::Ink::red: color = colors.red; break;
    }
    color.a *= static_cast<float>(motion::unit(stroke.opacity));
    return color;
}

D2D1_POINT_2F point(motion::Point p) {
    return D2D1::Point2F(static_cast<float>(p.x), static_cast<float>(p.y));
}

bool path(ID2D1Factory* factory, ID2D1RenderTarget* target, ID2D1Brush* brush, ID2D1StrokeStyle* style,
          const motion::Shape& shape, std::span<const motion::Segment> segments) {
    const auto width = static_cast<float>(shape.paint.width);
    if (segments.size() == 1 && segments.front().verb == motion::Verb::line) {
        target->DrawLine(point(shape.origin), point(segments.front().to), brush, width, style);
        return true;
    }
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geometry;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory->CreatePathGeometry(&geometry)) || FAILED(geometry->Open(&sink))) return false;
    sink->BeginFigure(point(shape.origin), D2D1_FIGURE_BEGIN_HOLLOW);
    for (const auto& seg : segments) {
        switch (seg.verb) {
            case motion::Verb::line: sink->AddLine(point(seg.to)); break;
            case motion::Verb::cubic:
                sink->AddBezier(D2D1::BezierSegment(point(seg.control1), point(seg.control2), point(seg.to)));
                break;
            case motion::Verb::quadratic:
                sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(point(seg.control1), point(seg.to)));
                break;
        }
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return false;
    target->DrawGeometry(geometry.Get(), brush, width, style);
    return true;
}

}  // namespace

bool render_motion(ID2D1Factory* factory, ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                   ID2D1StrokeStyle* line, ID2D1StrokeStyle* dots, const motion::Drawing& drawing,
                   const SignalColors& colors) {
    const std::span<const motion::Segment> segments(drawing.segments);
    for (const auto& shape : drawing.shapes) {
        if (shape.paint.opacity <= 0) continue;
        brush->SetColor(color_of(shape.paint, colors));
        if (shape.kind == motion::Kind::path) {
            D2D1_MATRIX_3X2_F previous{};
            const bool scale = shape.paint.scale_y != 1;
            if (scale) {
                target->GetTransform(&previous);
                target->SetTransform(D2D1::Matrix3x2F::Scale(1.0f, static_cast<float>(shape.paint.scale_y),
                                                             D2D1::Point2F(0, 8)) * previous);
            }
            const bool ok = path(factory, target, brush, shape.paint.dot_spacing > 0 && dots ? dots : line,
                                 shape, segments.subspan(shape.first, shape.count));
            if (scale) target->SetTransform(previous);
            if (!ok) return false;
        } else {
            const auto radius = static_cast<float>(shape.radius);
            const auto ellipse = D2D1::Ellipse(point(shape.origin), radius, radius);
            if (shape.kind == motion::Kind::ring)
                target->DrawEllipse(ellipse, brush, static_cast<float>(shape.paint.width), line);
            else target->FillEllipse(ellipse, brush);
        }
    }
    return true;
}

namespace {
design::Break signal_break(motion::Position at) noexcept {
    switch (at) {
        case motion::Position::connected: return design::Break::ok;
        case motion::Position::network: return design::Break::net;
        case motion::Position::campus: return design::Break::web;
        case motion::Position::disconnected: return design::Break::none;
        case motion::Position::uncertain: return design::Break::vague;
    }
    return design::Break::vague;
}

void aim_line(design::SignalLine& line, const motion::LineInput& input) {
    line.width = input.width;
    line.aim(signal_break(input.position), input.lift, input.busy && !input.history,
             input.details, input.history != nullptr);
}
}  // namespace

design::SignalLine still_signal(const motion::LineInput& input) {
    design::SignalLine result;
    result.reduce = true;
    aim_line(result, input);
    return result;
}

design::Tone signal_tone(const motion::LineInput& input) noexcept {
    switch (input.tone) {
        case motion::Tone::normal: return design::Tone::ok;
        case motion::Tone::inactive: return design::Tone::idle;
        case motion::Tone::warning: return design::Tone::warn;
        case motion::Tone::danger: return design::Tone::bad;
    }
    return design::Tone::idle;
}

std::vector<design::HistoryCut> history_cuts(const motion::LineInput& input, double extent) {
    std::vector<design::HistoryCut> cuts;
    if (!input.history || !(extent > .01)) return cuts;
    const auto span = std::max(0., input.width - design::size::history_spare);
    cuts.reserve(input.history->gaps.size());
    for (const auto& gap : input.history->gaps) {
        const auto x = 6 + (gap.first + gap.last) * .5 * span;
        const auto radius = std::max(3.5,(gap.last - gap.first) * .5 * span + 3) * std::min(1.,extent);
        if (!cuts.empty() && cuts.back().last >= x - radius)
            cuts.back().last = std::max(cuts.back().last,x + radius);
        else cuts.push_back({x - radius,x + radius});
    }
    return cuts;
}

void paint_history_marks(design::Kit& kit, const motion::LineInput& input) {
    if (!input.history) return;
    const auto span = std::max(0., input.width - design::size::history_spare);
    for (const auto& gap : input.history->gaps) {
        const double x = 6 + (gap.first + gap.last) * .5 * span;
        kit.history_mark({}, x, input.selected == gap.id, input.selected && input.selected != gap.id);
    }
    if (input.marker) kit.vrule(static_cast<float>(6 + *input.marker * span) - .5f, 7, 33, kit.colors().text3);
}

UINT SignalMotion::update(motion::LineInput next, bool visible, bool reduced, double now) noexcept {
    if (!visible || !next.visible || !std::isfinite(next.width) || next.width <= 0 || !std::isfinite(now)) {
        stop();
        return 0;
    }
    next.reduce |= reduced;
    const bool reset = !visible_ || next.attachment != input_.attachment || next.width != input_.width;
    if (reset || next.reduce || next.history || input_.history) {
        pressed_ = released_this_frame_ = false;
    } else {
        next.cursor = input_.cursor;
        next.pull = input_.pull;
    }
    const bool was_active = active_;
    const bool resume_sweep = line_.reduce && next.busy && !next.history;
    const bool changed = next.position != input_.position || next.lift != input_.lift ||
                         next.details != input_.details || next.reduce != input_.reduce ||
                         next.busy != input_.busy || bool(next.history) != bool(input_.history);
    if (reset || next.reduce) {
        line_ = still_signal(next);
        active_ = false;
    }
    // 快速切换站点时，各圆点从当前半径继续过渡。
    const bool animate_stations = !reset && !next.reduce && next.details && input_.details && !next.history && !input_.history;
    for (std::size_t i = 0; i < stations_.size(); ++i) {
        emphasis_[i] = stations_[i].update(next.station == static_cast<int>(i), now,
                                          animate_stations, next.station != input_.station);
        active_ |= emphasis_[i] != stations_[i].to;
    }
    line_.reduce = next.reduce;
    if (!next.reduce) {
        if (resume_sweep || (reset && next.busy && !next.history) || (!reset && changed)) {
            aim_line(line_, next);
            active_ = true;
        }
        if (!reset && !next.history && !input_.history && !released_this_frame_ &&
            input_.position == next.position && line_.quiet()) {
            if (next.probing && !input_.probing && !input_.busy) line_.pluck(6, design::Touch::sample);
            else if (next.result && input_.result != next.result) line_.pluck(3, design::Touch::sample);
        }
        line_.pointer_x = next.cursor;
        active_ |= line_.hover.to != next.pull || !line_.quiet();
        line_.hover.to = next.pull;
    }
    if (active_ && (!was_active || reset)) last_frame_ = now;
    visible_ = true;
    input_ = std::move(next);
    return active_ ? motion::frame_interval_ms : 0;
}

bool SignalMotion::pointer(SignalPointer phase, double x, double y) noexcept {
    if (!visible_ || input_.history || input_.reduce || !std::isfinite(x) || !std::isfinite(y)) return false;
    const auto before = input_.pull;
    const auto previous_x = input_.cursor;
    switch (phase) {
        case SignalPointer::press:
            pressed_ = true;
            press_y_ = y;
            input_.pull = motion::LineInput::press(0);
            break;
        case SignalPointer::drag:
            if (!pressed_) return false;
            input_.pull = motion::LineInput::drag(y - press_y_);
            break;
        case SignalPointer::release:
            if (!pressed_) return false;
            input_.released_pull = line_.hover.v;
            line_.pluck(std::min(12., 4 + std::abs(input_.released_pull) * .45),
                        design::Touch::touch, input_.released_pull);
            released_this_frame_ = true;
            pressed_ = false;
            input_.pull = 0;
            break;
        case SignalPointer::hover:
            if (pressed_) return false;
            input_.pull = motion::LineInput::hover(y);
            break;
        case SignalPointer::leave:
            if (pressed_) return false;
            [[fallthrough]];
        case SignalPointer::cancel:
            pressed_ = false;
            input_.pull = 0;
            return before != 0;
    }
    input_.cursor = std::clamp(x, 0.0, input_.width);
    return phase == SignalPointer::release || before != input_.pull ||
           (input_.pull != 0 && previous_x != input_.cursor);
}

bool SignalMotion::step(double now) noexcept {
    if (!active_ || !std::isfinite(now) || now <= last_frame_) return false;
    released_this_frame_ = false;
    active_ = line_.step(now - last_frame_);
    for (std::size_t i = 0; i < stations_.size(); ++i) {
        emphasis_[i] = stations_[i].sample(now);
        active_ |= emphasis_[i] != stations_[i].to;
    }
    last_frame_ = now;
    return true;
}

void SignalMotion::suspend() noexcept {
    if (!visible_) return;
    active_ = pressed_ = released_this_frame_ = false;
    input_.cursor = input_.pull = input_.released_pull = 0;
    line_ = still_signal(input_);
    for (std::size_t i = 0; i < stations_.size(); ++i)
        emphasis_[i] = stations_[i].update(input_.station == static_cast<int>(i), last_frame_, false);
}

void SignalMotion::stop() noexcept {
    if (!visible_) return;
    visible_ = active_ = pressed_ = released_this_frame_ = false;
    input_ = {};
    line_ = {};
}

void SignalMotion::draw(design::Kit& kit, const motion::LineInput& display) const {
    const auto cuts = history_cuts(display,visible_ ? line_.past.v : 1.);
    if (visible_) kit.signal(line_, {}, signal_tone(display), display.station,cuts,&emphasis_);
    else kit.signal(still_signal(display), {}, signal_tone(display), display.station,cuts);
    if (!cuts.empty() || display.marker) paint_history_marks(kit, display);
}

}  // namespace szu::app
