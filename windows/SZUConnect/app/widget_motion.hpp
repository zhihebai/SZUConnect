// 控件级动效。按控件编号记住悬停、按下、选中、位置和出现的进度，页面每次重建都接着原来的数值走。
// 只做计算，不碰窗口：begin → 每个控件取一次 → end 告诉调用处还要不要下一帧。
// 时长取自 WinUI：悬停 83 毫秒，选中 167 毫秒，展开与换页 250–333 毫秒。
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <string>
#include <unordered_map>
#include <utility>
#include "panel_motion.hpp"
#include "szu_design.hpp"

namespace szu::app {

enum class Ease { linear, out, stretch, switch_slide, css, extend, shrink };

inline double eased(Ease ease, double t) {
    t = std::clamp(t, 0.0, 1.0);
    if (ease == Ease::linear) return t;
    if (ease == Ease::extend) return motion::Curve{.6, 0, .8, .4}(t);
    if (ease == Ease::shrink) return motion::Curve{.1, .8, .2, 1}(t);
    if (ease == Ease::switch_slide || ease == Ease::css) {
        if (t == 0 || t == 1) return t;
        // 旋钮位移曲线 (.17,.9,.2,1)，颜色过渡曲线 (.25,.1,.25,1)。
        const bool slide = ease == Ease::switch_slide;
        const auto cubic = [](double a, double b, double s) {
            return s * (3 * (1 - s) * ((1 - s) * a + s * b) + s * s);
        };
        double low = 0, high = 1;
        for (int i = 0; i < 16; ++i) {
            const double mid = (low + high) / 2;
            if (cubic(slide ? .17 : .25, slide ? .2 : .25, mid) < t) low = mid;
            else high = mid;
        }
        return cubic(slide ? .9 : .1, 1, (low + high) / 2);
    }
    if (ease == Ease::stretch) return t < 0.5 ? 4 * t * t * t : 1 - std::pow(-2 * t + 2, 3) / 2;
    const double s = std::cbrt(t);           // x = s³，y = 3s² − 2s³
    return s * s * (3 - 2 * s);
}

struct MotionTrack {
    double from = 0, to = 0, start = 0, seconds = 0;
    Ease ease = Ease::out;
    bool set = false;

    double at(double now) const {
        if (!set || seconds <= 0 || now >= start + seconds) return to;
        return from + (to - from) * eased(ease, (now - start) / seconds);
    }
    bool moving(double now) const { return set && seconds > 0 && now < start + seconds; }
    void jump(double value) { from = to = value; seconds = 0; set = true; }
    void go(double value, double now, double time, Ease curve = Ease::out) {
        if (!set) return jump(value);
        if (value == to) return;
        from = at(now);
        if (from == value || time <= 0) return jump(value);
        to = value;
        start = now;
        seconds = time;
        ease = curve;
    }
};

/// 一个控件这一帧该长什么样。绘制只读这里，不自己判断悬停和选中。
struct WidgetLook {
    float hover = 0, press = 0;   // 0–1
    double on = -1;               // 选中进度；−1 表示这个控件没有选中状态
    float dx = 0, dy = 0;         // 相对最终位置的偏移，DIP
    float grow = 0;               // 卡片底边的偏移，DIP
    float alpha = 1;
    float turn = 0;               // 图标转角，度
    bool sampled = false;         // 首帧的进度 0 也是有效采样
    double on_color = -1, knob_on = -1;
    float knob_hover = -1, knob_press = -1;
    // 与控件矩形同一套内容坐标，滚动由宿主统一处理。
    float clip_bottom = std::numeric_limits<float>::infinity();
    bool readable(float bottom) const { return alpha >= .8f && bottom + dy <= clip_bottom + .01f; }
};

// 三个标题和最后一组的下边界。用上次实际画出的坐标起步，反向时不跳到目标帧。
class StationMotion {
public:
    using Tops = std::array<float, 4>;
    struct Frame {
        Tops top{};
        std::array<float, 3> open{};
    };
    void layout(Tops tops, int selected, float scroll, double now, bool animate) {
        if (ready_ && animate && selected == selected_ && tops == target_.top) return;
        const bool turn = ready_ && animate && selected != selected_;
        from_ = frame_;
        for (auto& y : from_.top) y += scroll - scroll_;
        target_ = {tops, {}};
        if (selected >= 0 && selected < 3) target_.open[static_cast<std::size_t>(selected)] = 1;
        selected_ = selected;
        ready_ = true;
        scroll_ = scroll;
        start_ = now;
        moving_ = turn;
        frame_ = turn ? from_ : target_;
    }
    bool sample(double now, float scroll, bool animate) {
        scroll_ = scroll;
        if (!moving_) return false;
        const auto t = (now - start_) / motion::WindowMotion::panel_duration;
        if (!animate || t >= 1) {
            frame_ = target_;
            moving_ = false;
            return false;
        }
        const auto u = static_cast<float>(motion::resize_curve(t));
        for (std::size_t i = 0; i < frame_.top.size(); ++i)
            frame_.top[i] = std::lerp(from_.top[i], target_.top[i], u);
        for (std::size_t i = 0; i < frame_.open.size(); ++i)
            frame_.open[i] = std::lerp(from_.open[i], target_.open[i], u);
        return true;
    }
    void follow(const std::string& key, float bottom, WidgetLook& look, bool chevron = false) const {
        if (!ready_ || !key.starts_with("station.")) return;
        const auto index = static_cast<std::size_t>(key.back() - '0');
        if (index >= frame_.top.size()) return;
        look.dy = frame_.top[index] - target_.top[index];
        if (index >= frame_.open.size()) return;
        if (chevron) look.on = frame_.open[index];
        if (!key.starts_with("station.body.") || !moving_) return;
        // 没有足够的空间展示一行时使其淡出，文字和操作均不越过下一标题。
        const float room = frame_.top[index + 1] - bottom - look.dy;
        look.alpha *= std::min(frame_.open[index], std::clamp(room / 8.f, 0.f, 1.f));
    }
    int selected() const { return selected_; }
    const Tops& tops() const { return target_.top; }
    bool moving() const { return moving_; }
private:
    Frame frame_{}, from_{}, target_{};
    int selected_ = -1;
    float scroll_ = 0;
    double start_ = 0;
    bool ready_ = false, moving_ = false;
};

class WidgetMotion {
public:
    void begin(double now, bool animate) {
        now_ = now;
        if (!animate && animate_) {
            // 关闭动画后原生输入框立刻就位，恢复动画时也不重放半截。
            finish_page();
            stop_spin();
            for (auto& [key, item] : items_) {
                item.y.jump(0);
                item.bottom.jump(0);
                item.seen.jump(1);
            }
        }
        animate_ = animate;
        active_ = false;
        ++frame_;
    }
    void field(const std::string& id, bool focused, WidgetLook& look) {
        auto& item = items_[id];
        item.frame = frame_;
        look.on_color = transition(item.color, focused ? 1 : 0, design::time::faster, Ease::css);
    }
    /// 悬停、按下、选中。on 传 −1 表示没有选中状态。
    void feel(const std::string& id, bool hovered, bool pressed, double on, WidgetLook& look,
              bool checkbox = false, bool knob = true) {
        if (id.empty()) return;
        auto& item = items_[id];
        item.frame = frame_;
        look.sampled = true;
        look.hover = static_cast<float>(transition(item.hover, hovered || pressed ? 1 : 0, design::time::faster, Ease::css));
        look.press = static_cast<float>(transition(item.press, pressed ? 1 : 0, design::time::faster, Ease::css));
        look.on_color = on < 0 ? -1 : transition(item.color, on, design::time::faster, Ease::css);
        if (checkbox && on >= 0) {
            // 只有从空框开始画勾才等底色先显现。中途折返直接接上当前笔画。
            if (animate_ && on == 1 && item.on.set && item.on.to == 0 && !item.on.moving(now_))
                item.on.go(1, now_ + .040, .250, Ease::switch_slide);
            look.on = on == 1 ? transition(item.on, on, .250, Ease::switch_slide)
                              : transition(item.on, on, .083, Ease::css);
            look.knob_on = look.knob_hover = look.knob_press = -1;
            return;
        }
        look.on = on < 0 ? -1 : transition(item.on, on, .250, Ease::out);
        if (!knob) return;
        look.knob_on = on < 0 ? -1 : transition(item.knob, on, .250, Ease::switch_slide);
        look.knob_hover = on < 0 ? -1.f : static_cast<float>(transition(item.grow, hovered || pressed ? 1 : 0, .167, Ease::out));
        look.knob_press = on < 0 ? -1.f : static_cast<float>(transition(item.squeeze, pressed ? 1 : 0, .167, Ease::out));
    }
    /// 选项卡指示条：先向目标方向拉长，再收到新位置。返回左端和宽度。
    void pill(float x, float width, float& left, float& right) {
        const double a = x, b = x + width;
        if (!animate_ || !pill_left_.set || frame_ > pill_frame_ + 1) {
            pill_left_.jump(a);
            pill_right_.jump(b);
        } else if (a != pill_left_.to || b != pill_right_.to) {
            // 前 38% 伸展，后 62% 收回。反转或跨选项时从当前两端重算，
            // 目标已经在指示条以内时直接收拢，不再等一轮空动画。
            const auto l = pill_left_.at(now_), r = pill_right_.at(now_);
            const double lead = a < l || b > r ? .333 * .38 : 0;
            const auto move = [&](MotionTrack& t, double current, double goal, bool outward) {
                t.jump(current);
                if (outward) t.go(goal, now_, lead, Ease::extend);
                else t.go(goal, now_ + lead, .333 * .62, Ease::shrink);
            };
            move(pill_left_, l, a, a < l);
            move(pill_right_, r, b, b > r);
        }
        left = static_cast<float>(value(pill_left_));
        right = static_cast<float>(value(pill_right_));
        pill_frame_ = frame_;
    }
    /// 页面重建后调用一次：把每个锚点新旧位置的差变成一段滑动；新出现的锚点淡入。
    void place(const std::string& anchor, double top, double bottom) { next_[anchor] = {top, bottom}; }
    bool relocated(const std::string& anchor) const {
        const auto old = placed_.find(anchor), next = next_.find(anchor);
        return old != placed_.end() && next != next_.end() && old->second.top != next->second.top;
    }
    void settle(double now, bool animate, bool same_page) {
        now_ = now;
        const bool move = animate && same_page && laid_out_;
        if (move) animate_ = true;
        for (const auto& [key, spot] : next_) {
            const auto old = placed_.find(key);
            auto& item = items_[key];
            item.frame = frame_;
            item.edge = spot.bottom;
            if (!move) {
                item.y.jump(0);
                item.bottom.jump(0);
                item.seen.jump(1);
            } else if (old == placed_.end()) {
                item.y.jump(0);
                item.bottom.jump(0);
                item.seen.jump(0);
                item.seen.go(1, now + 0.090, 0.167, Ease::linear);
            } else {
                slide(item.y, old->second.top - spot.top, now);
                slide(item.bottom, old->second.bottom - spot.bottom, now);
                if (!item.seen.set) item.seen.jump(1);
            }
        }
        // 先算完仍在场的行，才能按它们正在移动的边界展开正文。与哈希表遍历顺序无关。
        const bool retained_card = move && std::any_of(next_.begin(), next_.end(), [&](const auto& entry) {
            return entry.first.starts_with("card.") && placed_.contains(entry.first);
        });
        if (retained_card) {
            for (const auto& [key, spot] : next_)
                if (!placed_.contains(key) && !key.starts_with("card.")) reveal(key, spot, now);
        }
        placed_ = std::move(next_);
        next_.clear();
        laid_out_ = true;
    }
    void follow(const std::string& anchor, WidgetLook& look, bool card) {
        if (anchor.empty()) return;
        const auto it = items_.find(anchor);
        if (it == items_.end()) return;
        it->second.frame = frame_;
        look.dy = static_cast<float>(value(it->second.y));
        const float bottom = static_cast<float>(value(it->second.bottom));
        look.grow = card ? bottom : look.dy;
        if (bottom + .01f < look.dy && !anchor.starts_with("card."))
            look.clip_bottom = static_cast<float>(it->second.edge) + bottom;
        look.alpha *= static_cast<float>(it->second.seen.set ? value(it->second.seen) : 1);
    }
    /// 换页：内容从点的那一侧滑入。direction 为 −1 或 1。
    void turn_page(double now, int direction, bool animate, int from = -1, int to = -1) {
        placed_.clear();
        laid_out_ = false;
        now_ = now;
        if (!animate) {
            finish_page();
            return;
        }
        animate_ = true;
        // 只画当前页，原生输入框不参与合成。立即点回前一页时只退回已走过的距离。
        constexpr double travel = 36;
        const bool back = to >= 0 && to == previous_page_ && page_.moving(now);
        const auto distance = back ? 1. - std::abs(page_.at(now)) / travel : 1.;
        const auto opacity = back ? 1. - page_seen_.at(now) : 0.;
        previous_page_ = from;
        page_.jump(direction * travel * distance);
        page_.go(0, now, design::time::page * distance);
        page_seen_.jump(opacity);
        page_seen_.go(1, now, design::time::page * .35 * (1. - opacity));
    }
    void page(WidgetLook& look) {
        if (!page_.set) return;
        look.dx += static_cast<float>(value(page_));
        if (page_seen_.set) look.alpha *= static_cast<float>(value(page_seen_));
    }
    void finish_page() { page_.jump(0); page_seen_.jump(1); }
    bool turning() const { return page_.moving(now_); }
    void stop_spin() { spinning_ = false; rest_ = {}; }
    /// 刷新箭头：转的时候匀速，停下时把剩下的角度转完，不跳回原位。
    float spin(bool running) {
        if (!animate_) return running ? static_cast<float>(std::fmod(now_, 0.9) / 0.9 * 360) : 0;
        if (running) {
            if (!spinning_) {
                spinning_ = true;
                spin_start_ = now_;
            }
            active_ = true;
            const double angle = std::fmod((now_ - spin_start_) / 0.9, 1.0) * 360;
            rest_.jump(angle);
            return static_cast<float>(angle);
        }
        if (spinning_) {
            spinning_ = false;
            rest_.go(360, now_, 0.25 + 0.35 * (360 - rest_.to) / 360, Ease::out);
        }
        const double angle = value(rest_);
        return angle >= 360 ? 0 : static_cast<float>(angle);
    }
    double now() const { return now_; }
    void keep() { active_ = true; }   // 窗口还有别的缓动在走，例如滚动
    /// 还有没有没走完的。没有就停掉帧时钟。
    bool end() {
        if (frame_ % 240 == 0)
            for (auto it = items_.begin(); it != items_.end();) it = frame_ - it->second.frame > 240 ? items_.erase(it) : ++it;
        return active_;
    }
    bool sliding(const std::string& anchor) const {
        const auto it = items_.find(anchor);
        return it != items_.end() && (it->second.y.moving(now_) || it->second.bottom.moving(now_) || it->second.seen.moving(now_));
    }
    void reset() {
        items_.clear();
        placed_.clear();
        next_.clear();
        page_ = page_seen_ = pill_left_ = pill_right_ = rest_ = {};
        spinning_ = active_ = laid_out_ = false;
    }
    std::size_t size() const { return items_.size(); }

private:
    struct Item {
        MotionTrack hover, press, on, y, bottom, seen, color, knob, grow, squeeze;
        unsigned long long frame = 0;
        double edge = 0;
    };
    struct Spot { double top, bottom; };
    void reveal(const std::string& key, const Spot& body, double now) {
        // 同一张卡片的前后行分别限定新内容的上沿和下沿；末行随卡片底边。
        const auto parent = std::find_if(next_.begin(), next_.end(), [&](const auto& entry) {
            return entry.first.starts_with("card.") && placed_.contains(entry.first) &&
                   entry.second.top <= body.top && body.bottom <= entry.second.bottom;
        });
        if (parent == next_.end()) return;
        auto& item = items_.at(key);
        const auto& card = items_.at(parent->first);
        auto bounds = parent->second;
        item.y = card.y;
        item.bottom = card.bottom;
        for (const auto& [other, box] : next_) {
            if (!placed_.contains(other) || other.starts_with("card.")) continue;
            if (box.bottom > bounds.top && box.bottom <= body.top) {
                bounds.top = box.bottom;
                item.y = items_.at(other).bottom;
            }
            if (box.top < bounds.bottom && box.top >= body.bottom) {
                bounds.bottom = box.top;
                item.bottom = items_.at(other).y;
            }
        }
        // 由裁切露出的文字无需再等 90ms。换行而没有高度变化时仅淡入。
        if (item.bottom.at(now) < item.y.at(now)) item.seen.jump(1);
        else {
            item.seen.jump(0);
            item.seen.go(1, now, .167);
        }
    }
    double value(const MotionTrack& track) {
        if (!animate_) return track.to;
        active_ |= track.moving(now_);
        // 延迟开始的淡入：还没到时间就保持起点
        return now_ < track.start ? track.from : track.at(now_);
    }
    double step(MotionTrack& track, double target, double seconds, Ease ease) {
        if (animate_) track.go(target, now_, seconds, ease);
        else track.jump(target);
        return value(track);
    }
    // CSS 二态过渡中途折返时，回程时长只占已走过的比例。
    // 每个属性用自己的当前值，避免短按过后底色或旋钮仍拖着完整一轮。
    double transition(MotionTrack& track, double target, double seconds, Ease ease) {
        if (animate_ && track.to != target && track.moving(now_) && (target == 0 || target == 1))
            seconds *= std::abs(target - track.at(now_));
        return step(track, target, seconds, ease);
    }
    void slide(MotionTrack& track, double delta, double now) {
        // 计时反馈或后台状态的同位刷新不能重新启动动画。
        if (delta == 0) return;
        const double carried = track.set ? track.at(now) + delta : delta;
        if (std::abs(carried) < 0.5) return track.jump(0);
        const auto fraction = track.moving(now) ? std::clamp(std::abs(carried / delta), .25, 1.) : 1.;
        track.jump(carried);
        track.go(0, now, .340 * fraction);
    }
    std::unordered_map<std::string, Item> items_;
    std::unordered_map<std::string, Spot> placed_, next_;
    MotionTrack page_, page_seen_, pill_left_, pill_right_, rest_;
    int previous_page_ = -1;
    double now_ = 0, spin_start_ = 0;
    unsigned long long frame_ = 0, pill_frame_ = 0;
    bool animate_ = false, active_ = false, spinning_ = false, laid_out_ = false;
};

}  // namespace szu::app
