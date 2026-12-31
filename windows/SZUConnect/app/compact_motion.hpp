#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>

#include <chrono>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <utility>
#include <vector>
#include "link_motion.hpp"
#include "szu_kit.hpp"

namespace szu::app {

struct ControlTransition {
    double from = 0, to = 0, since = 0;
    bool present = false;
    double sample(double now) const noexcept {
        const auto t = (now - since) / design::time::fast;
        if (from == to || t >= 1) return to;
        if (t <= 0) return from;
        const auto u = std::cbrt(t);
        return from + (to - from) * u * u * (3 - 2 * u);
    }
    double update(bool selected, double now, bool animate, bool retarget_group = false) noexcept {
        const double next = selected ? 1. : 0.;
        if (!present || !animate) from = to = next;
        else if (next != to || retarget_group) {
            from = sample(now);
            to = next;
            since = now;
        }
        present = true;
        return sample(now);
    }
};

inline double motion_clock() noexcept {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

inline bool limit_motion() noexcept {
    // Poll power policy at most once per second during continuous pointer motion or busy frames.
    static thread_local ULONGLONG next_check = 0;
    static thread_local bool saving = false;
    const auto now = GetTickCount64();
    if (now >= next_check) {
        SYSTEM_POWER_STATUS power{};
        saving = GetSystemMetrics(SM_REMOTESESSION) || (GetSystemPowerStatus(&power) && power.SystemStatusFlag == 1);
        next_check = now + 1000;
    }
    return saving;
}

enum class SignalPointer { hover, press, drag, release, cancel, leave };

template<class Revision>
inline bool released_live_signal(std::optional<Revision>& pressed, const Revision* current,
                                 bool enabled, bool inside) noexcept {
    const auto shown = std::exchange(pressed, std::nullopt);
    return enabled && inside && shown && current && *shown == *current;
}

// Session notifications can arrive in either order around suspend and resume.
// An unlock alone must not resume drawing on a sleeping display.
class VisualPause {
public:
    enum Reason : unsigned { display = 1, locked = 2, sleeping = 4, detached = 8 };
    bool set(Reason reason, bool active) noexcept {
        const bool prior = paused();
        if (active) reasons_ |= reason;
        else reasons_ &= ~reason;
        return paused() != prior;
    }
    bool paused() const noexcept { return reasons_ != 0; }

private:
    unsigned reasons_ = 0;
};

inline std::optional<motion::Id> released_history_gap(const std::shared_ptr<const motion::Timeline>& pressed,
        const std::shared_ptr<const motion::Timeline>& shown, std::optional<motion::Id> previewed,
        bool inside, double x, double width) noexcept {
    if (!inside || !pressed || pressed != shown || !previewed || !std::isfinite(width) || width <= 40 ||
        !std::isfinite(x) || x < 0 || x >= width || shown->hit(x, width) != previewed) return {};
    return previewed;
}

struct SignalColors {
    D2D1_COLOR_F ink{}, faint{}, green{}, orange{}, red{};
};

bool render_motion(ID2D1Factory* factory, ID2D1RenderTarget* target, ID2D1SolidColorBrush* brush,
                   ID2D1StrokeStyle* line, ID2D1StrokeStyle* dots, const motion::Drawing& drawing,
                   const SignalColors& colors);

design::SignalLine still_signal(const motion::LineInput& input);
design::Tone signal_tone(const motion::LineInput& input) noexcept;
void paint_history_marks(design::Kit& kit, const motion::LineInput& input);
std::vector<design::HistoryCut> history_cuts(const motion::LineInput& input, double extent);

class SignalMotion {
public:
    UINT update(motion::LineInput input, bool visible, bool reduced, double now) noexcept;
    bool pointer(SignalPointer phase, double x, double y) noexcept;
    bool step(double now) noexcept;
    void suspend() noexcept;
    void stop() noexcept;
    bool active() const noexcept { return active_; }
    void draw(design::Kit& kit, const motion::LineInput& display) const;
#ifdef SZU_VIEW_TESTING
    const design::SignalLine& line_for_testing() const noexcept { return line_; }
    const auto& emphasis_for_testing() const noexcept { return emphasis_; }
#endif

private:
    design::SignalLine line_;
    motion::LineInput input_{};
    std::array<ControlTransition, 3> stations_{};
    std::array<double, 3> emphasis_{};
    double press_y_ = 0, last_frame_ = 0;
    bool active_ = false;
    bool visible_ = false;
    bool pressed_ = false;
    bool released_this_frame_ = false;
};

}  // namespace szu::app
