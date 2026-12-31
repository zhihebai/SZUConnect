// 深大随连 连接线与展开动效。纯计算，不依赖 Windows，可在任何系统上单元测试。
#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

#include "szu_design.hpp"

namespace szu::design {

struct Pt { double x = 0, y = 0; };
inline constexpr double kPi = 3.14159265358979323846;
inline double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }
inline double lerp(double a, double b, double t) { return a + (b - a) * t; }
/// 平滑阶梯。v 从 a 到 b 时，返回值从 0 到 1，两端速度为零。
inline double ease(double v, double a, double b) { const double t = clamp01((v - a) / (b - a)); return t * t * (3 - 2 * t); }

/// 三次贝塞尔缓动。横轴是时间，不是曲线参数，所以要先反解。
struct Curve {
    double x1, y1, x2, y2;
    double operator()(double p) const {
        if (p <= 0) return 0;
        if (p >= 1) return 1;
        const auto f = [](double t, double a, double b) { const double u = 1 - t; return 3 * u * u * t * a + 3 * u * t * t * b + t * t * t; };
        double lo = 0, hi = 1;
        for (int i = 0; i < 24; ++i) { const double m = (lo + hi) / 2; (f(m, x1, x2) < p ? lo : hi) = m; }
        return f((lo + hi) / 2, y1, y2);
    }
};
inline constexpr Curve kStandard{0, 0, 0, 1};             // WinUI 的 ControlFastOutSlowInKeySpline，控件与窗口尺寸都用它
inline constexpr Curve kResize{0.30, 0.23, 0.28, 1};      // 面板高度变化

// ---------------------------------------------------------------- 弹簧
struct Spring {
    double v = 0, to = 0, speed = 0, k = 170, c = 22;
    Spring(double value, double stiffness, double damping) : v(value), to(value), k(stiffness), c(damping) {}
    void set(double x) { v = to = x; speed = 0; }
    bool step(double dt) {                                 // 返回是否还在动
        speed += ((to - v) * k - speed * c) * dt;
        v += speed * dt;
        return std::abs(to - v) > 0.0015 || std::abs(speed) > 0.01;
    }
};

// ---------------------------------------------------------------- 连接线
/// ok 接上 / web 断在校园网之后 / net 断在接入之后 / none 没有接入 / vague 说不清
enum class Break { ok, web, net, none, vague };
enum class Touch { sample, touch, contact };               // 检测、手指拨动、断线重新接上

class SignalLine {
public:
    double width = 324, y = 20, time = 0, pointer_x = 0, flare = 0;
    bool busy = false, reduce = false;                      // reduce：系统关闭了动画，直接到位
    Break at = Break::ok;
    Spring brk{0, 120, 20}, lift{1, 130, 13}, sag{0, 120, 16}, nodes{0, 160, 24}, middle{0, 160, 24}, reach{150, 145, 20}, past{0, 150, 24}, hover{0, 420, 15}, sweep{0, 240, 30};

    double x1() const { return size::line_start; }                        // 第一站
    double x2() const { return std::round(width * 0.5); }   // 校园网
    double xd() const { return width - size::line_end; }                // 圆点
    bool joined() const { return lift.v >= 1 && sag.v <= 0.001; }
    bool loose() const { return lift.v < 0.97 && sag.v < 0.5; }

    /// 状态变化时调用一次。raise 是断开那截抬起的程度：确认 .34，提交 .64，待确认 .5，复查 .9。
    void aim(Break where, double raise, bool working, bool details_open, bool history_open) {
        const bool was_ok = at == Break::ok;
        const double a = where == Break::web ? x2() : where == Break::none ? 4 : x1();
        if (where != Break::ok) { if (lift.to == 1 && lift.v > 0.9) brk.set(a); else brk.to = a; }
        reach.to = where == Break::none ? 66 : 150;
        if (lift.v > 0.97) reach.set(reach.to);
        lift.to = where == Break::ok ? 1 : raise;
        sag.to = where == Break::vague ? 1 : 0;
        nodes.to = where == Break::none || (where == Break::ok && !details_open) ? 0 : 1;
        middle.to = where == Break::net || where == Break::web || (details_open && where == Break::ok) ? 1 : 0;
        past.to = history_open && !details_open ? 1 : 0;
        at = where; busy = working; sweep.to = working && !reduce ? 1 : 0;
        if (where != Break::ok) std::erase_if(waves_, [](const Wave& w) { return w.wait; });
        if (reduce) { settle(); return; }
        if (where == Break::ok && !was_ok) { pluck(9, Touch::contact); if (!history_open) flare = 1; }   // 唯一隆重的一刻：重新接上
    }
    void pluck(double amplitude, Touch kind, double pull = 0) {
        if (reduce) return;
        const bool taut = std::abs(pull) > 3;
        if (waves_.size() > 3) waves_.erase(waves_.begin());
        waves_.push_back({amplitude, 0, kind == Touch::touch ? (taut ? 0.055 : 0.085) : kind == Touch::contact ? 0.045 : 0.065, taut && pull > 0 ? -1.0 : 1.0, kind == Touch::contact});
    }
    bool quiet() const { return waves_.empty(); }
    std::size_t pulse_count() const { return waves_.size(); }
    void settle() { for (Spring* s : all()) s->set(s->to); waves_.clear(); flare = 0; }

    /// 每帧调用。dt 限制在 1–32 毫秒。返回 false 就停掉时钟，静止时不占 CPU。
    bool step(double dt) {
        dt = std::min(0.032, std::max(0.001, dt));
        bool live = busy && !reduce;
        time += dt; flare = std::max(0.0, flare - dt / 0.9);
        for (Spring* s : all()) for (int i = 0; i < 2; ++i) live = s->step(dt / 2) || live;   // 每帧分两步积分。
        if (lift.to == 1 && lift.v > 1) lift.set(1);        // 线头停在插座上，回弹交给弦
        const bool on = joined();
        for (auto& w : waves_) if (!w.wait || on) { w.wait = false; w.t += dt; }
        std::erase_if(waves_, [](const Wave& w) { return !w.wait && w.t >= 1.5; });
        if (live || !waves_.empty() || flare > 0) return true;
        settle();                                           // 停下时精确落在目标上
        return false;
    }
    /// 这一帧的线。最后一个点就是线头。
    std::vector<Pt> points() const {
        const double end = xd(), a = std::min(brk.v, end - 8), u = lift.v, D = end - a, L = std::min(D, reach.v), drop = std::min(27.0, L * 0.3);
        const Pt hang[4]{{a, y}, {a + L * .32, y + .5}, {a + L * .47, y + 5}, {a + L * .5, y + drop}}, tight[4]{{a, y}, {a + D / 3, y}, {a + D * 2 / 3, y}, {end - 5, y}};
        Pt c[4];
        for (int i = 0; i < 4; ++i) c[i] = {lerp(hang[i].x, tight[i].x, u), lerp(hang[i].y, tight[i].y, u)};
        std::vector<Pt> out;
        const int n1 = std::max(2, static_cast<int>(std::floor(a / 5 + 0.5))), n2 = 40;
        for (int i = 0; i <= n1; ++i) out.push_back({a * i / n1, y});
        const double cut = 1 - clamp01(sag.v);
        if (cut > 0.02) for (int i = 1; i <= n2; ++i) {
            const double t = i / static_cast<double>(n2) * cut, m = 1 - t, k[4]{m * m * m, 3 * m * m * t, 3 * m * t * t, t * t * t};
            Pt p; for (int j = 0; j < 4; ++j) { p.x += c[j].x * k[j]; p.y += c[j].y * k[j]; }
            out.push_back(p);
        }
        const double total = out.back().x != 0 ? out.back().x : 1;
        for (Pt& q : out) {
            const double s = clamp01(q.x / total), env = std::sin(kPi * s) * clamp01(u);
            double d = 0;
            for (const Wave& w : waves_) {
                if (w.wait) continue;
                const double p = std::max(0.0, w.t - w.attack), r = std::min(1.0, w.t / w.attack);
                d += w.dir * w.A * r * r * (3 - 2 * r) * std::exp(-4.2 * p) * (std::sin(kPi * s) * std::cos(38 * p) + .45 * std::sin(2 * kPi * s) * std::cos(71 * p) + .2 * std::sin(5 * kPi * s) * std::cos(150 * p) * std::exp(-5 * p));
            }
            if (sweep.v > 0.001) d += 1.5 * sweep.v * std::sin(2 * kPi * (s * 2.4 - time * 1.55)) * std::sin(kPi * s);
            if (hover.v != 0) d += hover.v * std::exp(-std::pow((q.x - pointer_x) / 46, 2)) * env;
            q.y += d;
        }
        return out;
    }
    /// 说不清断在哪里时的下垂虚线。圆头，线宽 1.8，间隔 6，透明度 = sag。
    std::vector<Pt> dots() const {
        std::vector<Pt> out;
        if (sag.v <= 0.02) return out;
        for (int i = 0; i <= 24; ++i) { const double t = i / 24.0, m = 1 - t, a = x1(), b = xd() - 6; out.push_back({m * m * a + 2 * m * t * (a + b) / 2 + t * t * b, m * m * y + 2 * m * t * (y + 30 * sag.v) + t * t * y}); }
        return out;
    }
    double flare_radius() const { return flare > 0 ? 4.2 + 16 * (1 - flare) : 0; }
    double flare_alpha() const { return 0.42 * flare * flare; }

private:
    struct Wave { double A, t, attack, dir; bool wait; };
    std::vector<Wave> waves_;
    std::array<Spring*, 9> all() { return {&brk, &lift, &sag, &nodes, &middle, &reach, &past, &hover, &sweep}; }
};

// ---------------------------------------------------------------- 托盘展开与收回
/// 只存三个量，其余都由行程推出，所以任何时刻反向都不会跳。
struct Pose {
    double extent = 0, opacity = 0, content = 0;
    double scale() const { return 0.035 + 0.965 * extent; }
    double travel() const { const double r = std::max(0.0, 1 - extent / time::contact); return 1 - r * r; }
    double lift() const { return 1 - ease(extent, 0, time::contact); }
    double bend() const { const double t = travel(); return 4 * t * (1 - t) * ease(extent, 0.055, 0.49); }
    double ink() const { return 1 - ease(extent, 0.18, time::contact); }
    double text() const { return content * ease(travel(), 0.7, 0.91); }             // 文字最后到，不会被线划过
    double settle() const { return ease(extent, time::contact, 0.97); }
    double chevron() const { return ease(extent, 0.20, 0.48); }                     // 托盘里的小箭头
};
inline constexpr Pose kClosed{0, 0, 0}, kOpen{1, 1, 1};

struct Flight {
    static constexpr double glide = 0.12;                     // 反向时，原来的速度在这段时间里衰减完
    bool opening; Pose from; double duration, velocity;
    /// 从图标或面板的静止状态出发时 v = 0；中途反向时用 reversed()，它会带上当时的速度，不会顿一下。
    Flight(bool open, Pose origin, double v = 0) : opening(open), from(origin), velocity(v) {
        const double remaining = std::max(0.0, open ? 1 - origin.extent : origin.extent);
        duration = (open ? time::open : time::close) * (0.38 + 0.62 * std::sqrt(remaining));
    }
    Pose at(double t) const {
        if (t <= 0) return from;
        const Pose to = opening ? kOpen : kClosed;
        if (t >= duration) return to;
        const double p = t / duration, k = opening ? 8.1 : 6.8, lead = opening ? 0.70 : 0.55, u = p * (lead + p * (3 - 2 * lead + (lead - 2) * p));
        const double s = clamp01((1 - (1 + k * u) * std::exp(-k * u)) / (1 - (1 + k) * std::exp(-k)));
        const double carry = velocity != 0 && t < glide ? velocity * t * (1 - t / glide) * (1 - t / glide) : 0;
        return {clamp01(lerp(from.extent, to.extent, s) + carry), lerp(from.opacity, to.opacity, opening ? ease(s, 0, 0.42) : ease(s, 0.45, 0.96)), lerp(from.content, to.content, opening ? ease(s, 0.28, 0.84) : ease(s, 0.12, 0.65))};
    }
    double speed(double t) const { constexpr double e = 0.004; return (at(t + e).extent - at(std::max(0.0, t - e)).extent) / (t < e ? e + t : 2 * e); }
    Flight reversed(double t) const { return Flight(!opening, at(t), speed(t)); }
};

/// 16 × 16 的托盘符号。连接时圆点实心并落在线上，断开时圆点空心、线垂下来。
/// idle：还没确认。线是直的，圆点空心，不冒充断线。
enum class Mark { ok, busy, cut, none, idle };
struct TrayMark {
    static constexpr double box = 16, pen = 1.5, ring_pen = 1.3, dot_x = 12.7, y_on = 8, y_off = 6.2, dot = 2.6, ring = 2.1;
    Mark kind = Mark::ok;
    double wave = 2.2;
    bool flat() const { return kind != Mark::cut && kind != Mark::none; }    // 线是不是直的
    bool solid() const { return kind == Mark::ok || kind == Mark::busy; }    // 圆点是不是实心
    double y() const { return flat() ? y_on : y_off; }
    std::vector<Pt> strand() const { return strand(wave); }
    std::vector<Pt> strand(double amplitude) const {
        std::vector<Pt> o;
        const auto cubic = [&o](Pt a, Pt b, Pt c, Pt d) { for (int i = o.empty() ? 0 : 1; i <= 14; ++i) { const double t = i / 14.0, m = 1 - t; o.push_back({m * m * m * a.x + 3 * m * m * t * b.x + 3 * m * t * t * c.x + t * t * t * d.x, m * m * m * a.y + 3 * m * m * t * b.y + 3 * m * t * t * c.y + t * t * t * d.y}); } };
        const double w = (9.4 - 1) / 3, y0 = y_on;
        switch (kind) {
            case Mark::ok: case Mark::idle: for (int i = 0; i <= 28; ++i) o.push_back({1 + (kind == Mark::idle ? 7.8 : 8.4) * i / 28, y0}); break;
            case Mark::busy:
                cubic({1, y0}, {1 + w * .5, y0}, {1 + w * .5, y0 - amplitude}, {1 + w, y0 - amplitude});
                cubic({1 + w, y0 - amplitude}, {1 + w * 1.5, y0 - amplitude}, {1 + w * 1.5, y0 + amplitude}, {1 + w * 2, y0 + amplitude});
                cubic({1 + w * 2, y0 + amplitude}, {1 + w * 2.5, y0 + amplitude}, {1 + w * 2.5, y0}, {1 + w * 3, y0}); break;
            case Mark::cut: o.push_back({1, 6.2}); cubic({3.6, 6.2}, {6.1, 6.2}, {7.5, 7.5}, {7.8, 11.8}); o.insert(o.begin() + 1, {3.6, 6.2}); break;
            case Mark::none: cubic({1, 6.2}, {2.7, 6.2}, {3.7, 7.3}, {3.9, 10.7}); break;
        }
        return o;
    }
};

/// 按弧长取样，形状完全不同的两根线也能一一对应。
class Strand {
public:
    explicit Strand(std::vector<Pt> p) : p_(std::move(p)) { d_.push_back(0); for (std::size_t i = 1; i < p_.size(); ++i) d_.push_back(d_.back() + std::hypot(p_[i].x - p_[i - 1].x, p_[i].y - p_[i - 1].y)); }
    Pt at(double u) const {
        const double w = u * length(); std::size_t i = 1;
        while (i + 1 < d_.size() && d_[i] < w) ++i;
        const double t = d_[i] == d_[i - 1] ? 0 : (w - d_[i - 1]) / (d_[i] - d_[i - 1]);
        return {p_[i - 1].x + (p_[i].x - p_[i - 1].x) * t, p_[i - 1].y + (p_[i].y - p_[i - 1].y) * t};
    }
    void knots(std::vector<double>& out) const { for (double v : d_) out.push_back(v / length()); }
private:
    double length() const { return d_.back() > 0 ? d_.back() : 1; }
    std::vector<Pt> p_; std::vector<double> d_;
};

enum class Edge { bottom, top, left, right };                // 任务栏在哪一边
struct FlightInput {
    double panel_x, panel_y, panel_w, panel_h;                // 面板展开后的位置，屏幕 DIP
    double icon_x, icon_y;                                    // 托盘图标中心，屏幕 DIP
    double line_top;                                          // 线区域顶边在面板里的 y
    Edge edge = Edge::bottom;
    double visible_room = 28;
};
/// 坐标单位为屏幕 DIP。面板绕 pivot 按 scale 缩放，再平移 shift。
struct FlightFrame {
    double pivot_x, pivot_y, scale, shift_x = 0, shift_y = 0, panel_opacity, text_opacity, radius, ink, settle, chevron;
    std::vector<Pt> strand; bool filled; Pt socket, origin; double socket_radius, pen, ring_pen, tip_radius, k;
    double socket_fill = -1;
    int focused_station = -1;
};
inline Pt fly(Pt a, Pt b, double t) { return t <= 0 ? a : t >= 1 ? b : Pt{a.x + (b.x - a.x) * t * (0.52 + 0.48 * t), a.y + (b.y - a.y) * t * (1.38 - 0.38 * t)}; }

inline FlightFrame panel_frame(const Pose& p, const FlightInput& in) {
    FlightFrame f{};
    const bool side = in.edge == Edge::left || in.edge == Edge::right;
    const double dir = in.edge == Edge::top || in.edge == Edge::left ? 1 : -1, s = p.scale();
    // 贴着图标的那条边不动，沿边方向以图标为中心
    const double px = side ? (in.edge == Edge::left ? 0 : in.panel_w) : std::min(in.panel_w - 6, std::max(6.0, in.icon_x - in.panel_x));
    const double py = side ? std::min(in.panel_h - 6, std::max(6.0, in.icon_y - in.panel_y)) : (in.edge == Edge::top ? 0 : in.panel_h);
    const double gap = side ? (in.edge == Edge::left ? in.panel_x - in.icon_x : in.icon_x - in.panel_x - in.panel_w) : (in.edge == Edge::top ? in.panel_y - in.icon_y : in.icon_y - in.panel_y - in.panel_h);
    // The glass is clipped to the work area, while the vector mark starts
    // at the real icon. Do not spend the first frames behind the taskbar.
    const double shift = -dir * std::max(0., std::min(gap, in.visible_room)) * p.lift();
    (side ? f.shift_x : f.shift_y) = shift;
    f.pivot_x = in.panel_x + px; f.pivot_y = in.panel_y + py; f.scale = s; f.panel_opacity = p.opacity; f.text_opacity = p.text(); f.ink = p.ink(); f.settle = p.settle(); f.chevron = p.chevron();
    f.radius = std::min(in.panel_h / 2, size::panel_radius / std::max(0.26, s));
    f.origin = {in.panel_x + px - px * s + f.shift_x, in.panel_y + f.shift_y + py + (in.line_top - py) * s};
    f.k = s;
    return f;
}

inline FlightFrame compose(const Pose& p, const FlightInput& in, const TrayMark& mark, const SignalLine& line) {
    auto f = panel_frame(p, in);
    const double dir = in.edge == Edge::top || in.edge == Edge::left ? 1 : -1, s = f.scale;
    const double ix = in.icon_x - 8, iy = in.icon_y - 8, travel = p.travel(), arc = p.bend();
    const Strand from(mark.strand()), to(line.past.to > 0 ?
        std::vector<Pt>{{0, line.y}, {line.xd() - 5, line.y}} : line.points());
    std::vector<double> us; to.knots(us); from.knots(us);
    for (int i = 0; i <= 32; ++i) us.push_back(i / 32.0);
    std::sort(us.begin(), us.end()); us.erase(std::unique(us.begin(), us.end()), us.end());
    for (double u : us) {
        const Pt a = from.at(u), b = to.at(u);
        Pt q = fly({ix + a.x, iy + a.y}, {f.origin.x + b.x * s, f.origin.y + b.y * s}, travel);
        q.y += dir * arc * (4.5 * (1 - u) - 4 * std::sin(kPi * u));
        f.strand.push_back(q);
    }
    f.socket = fly({ix + TrayMark::dot_x, iy + mark.y()}, {f.origin.x + line.xd() * s, f.origin.y + line.y * s}, travel);
    const double g = 1 - f.ink;
    f.filled = line.at == Break::ok || (mark.solid() && !line.loose());
    f.socket_radius = (mark.solid() ? TrayMark::dot : TrayMark::ring) * f.ink + (f.filled ? 4.95 : 4.2) * s * g;   // 实心 4.95，空心 4.2 再描 1.5，外径相同
    f.pen = 1.5 * s * g + TrayMark::pen * f.ink; f.ring_pen = 1.5 * s * g + TrayMark::ring_pen * f.ink; f.tip_radius = 2.8 * s * g;
    return f;
}

/// 拖出面板时的阻力：起初只跟 40%，到 18 DIP 时恰好跟上手，再脱离，不会突然跳一下。
inline double pull_follow(double distance) { const double t = std::min(1.0, distance / 18); return 0.4 + 0.6 * t * t * (3 - 2 * t); }

}  // namespace szu::design
