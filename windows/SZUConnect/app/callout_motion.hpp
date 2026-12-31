#pragma once

#include "compact_motion.hpp"
#include "scene.hpp"
#include "szu_design.hpp"
#include "szu_frame_clock.hpp"
#include "widget_motion.hpp"
#include <algorithm>

namespace szu::app {

// One compositor subscription per visible callout, shared by both directions
// and the same hover / press tracks used in the owner. No idle frames.
class CalloutMotion {
public:
    void policy(bool reduce_motion) {
        BOOL enabled = FALSE;
        animate_ = !reduce_motion && SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &enabled, 0) && enabled;
        if (!animate_ || limit_motion()) stop();
    }

    void enter(HWND window, UINT message, bool reverse = false) {
        transition(window, message, reverse ? progress_ : 0.f, 1.f);
    }
    void leave(HWND window, UINT message) {
        transition(window, message, progress_, 0.f);
    }
    void presented() {
        // Window creation and the first cloaked paint do not consume the transition.
        if (progress_ == start_) opened_ = motion_clock();
    }
    void stop() {
        clock_.stop();
        progress_ = target_;
        buttons_.reset();
    }
    bool running() const { return clock_.running(); }
    float progress() const { return progress_; }
    float opacity() const { return static_cast<float>(eased(Ease::css, progress_)); }

    bool frame(WPARAM ticket, bool visible, const Canvas& canvas) {
        if (!clock_.accept(ticket)) return false;
        if (!visible || canvas.occluded() || limit_motion()) stop();
        else if (progress_ != target_) {
            const float elapsed = static_cast<float>((motion_clock() - opened_) / design::time::fast);
            progress_ = target_ == 0 ? std::max(0.f, start_ - elapsed) : std::min(1.f, start_ + elapsed);
        }
        return visible;
    }

    void sample(HWND window, UINT message, Scene& scene, const Interaction& interaction) {
        const bool animate = animate_ && IsWindowVisible(window) && !limit_motion();
        if (!animate && running()) stop();
        const auto update = [&](bool moving) {
            buttons_.begin(motion_clock(), moving);
            for (auto& item : scene.widgets) {
                if (item.control != CompactControl::button) continue;
                const bool hot = item.enabled && item.id == interaction.hovered;
                buttons_.feel(item.id, hot, hot && item.id == interaction.pressed, -1, item.look);
            }
            return buttons_.end();
        };
        if (!update(animate) && progress_ == target_) {
            if (running()) clock_.stop();
        } else if (!running() && !clock_.start(window, message)) {
            stop();
            update(false);
        }
    }

private:
    // Reverse from the last painted pose. Reuse the subscription and walk
    // the same curve at the same speed over only the remaining distance.
    void transition(HWND window, UINT message, float from, float to) {
        target_ = to;
        if (from == to || !animate_ || limit_motion() || !clock_.start(window, message)) return stop();
        buttons_.reset();
        progress_ = start_ = from;
        presented();
    }
    design::FrameClock clock_;
    WidgetMotion buttons_;
    double opened_ = 0;
    float start_ = 0, progress_ = 1, target_ = 1;
    bool animate_ = false;
};

}  // namespace szu::app
