// 深大随连 Windows 控件绘制（Direct2D + DirectWrite）。
// 每个函数只画一个控件的一种状态，不处理输入、不保存状态，直接在现有的 WM_PAINT / Scene 里调用。
// 坐标均为 DIP，传进来的 Rect 就是控件的点击区域。
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <map>
#include <array>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "szu_design.hpp"
#include "szu_motion.hpp"

namespace szu::design {

struct Rect { float x = 0, y = 0, w = 0, h = 0; float right() const { return x + w; } float bottom() const { return y + h; } Rect inset(float d) const { return {x + d, y + d, w - 2 * d, h - 2 * d}; } };
struct Size { float w = 0, h = 0; };
struct HistoryCut { double first, last; };
enum class State { rest, hover, press, disabled };
/// 连续的手感：悬停和按下都是 0–1，由动画器推进，颜色和尺寸跟着渐变，不跳档。
struct Feel { float hover = 0, press = 0; bool enabled = true; Feel() = default; Feel(float h, float p, bool e = true) : hover(h), press(p), enabled(e) {} Feel(State s) : hover(s == State::hover || s == State::press ? 1.f : 0.f), press(s == State::press ? 1.f : 0.f), enabled(s != State::disabled) {} };
enum class Tone { idle, warn, bad, ok };                       // 线头和圆点的颜色
enum class Fill { standard, accent, danger, subtle };          // 按钮。一屏最多一个 accent
enum class Align { left, center, right };

/// 拉丁字母与数字用 Segoe UI Variable，汉字回退到微软雅黑 UI。两者都是系统字体，不需要打包。
struct Fonts { std::wstring latin = L"Segoe UI Variable Text", cjk = L"Microsoft YaHei UI", mono = L"Cascadia Mono"; };
struct Text { float size = type::body, line = type::body_line; int weight = type::regular; bool mono = false; };
inline constexpr Text kTitle{type::title, type::title_line, type::strong}, kAsk{type::ask, type::ask_line, type::strong}, kBody{}, kBodyStrong{type::body, type::body_line, type::strong},
    kCaption{type::caption, type::caption_line}, kCaptionStrong{type::caption, type::caption_line, type::strong}, kMono{type::caption, 18, type::regular, true};

class Kit {
public:
    /// target 由调用方持有。dark 只影响个别叠色，颜色全部来自 colors。
    Kit(ID2D1RenderTarget* target, IDWriteFactory* write, const Colors& colors, bool dark, Fonts fonts = {}, float text_scale = 1);
    ~Kit();
    Kit(const Kit&) = delete;
    Kit& operator=(const Kit&) = delete;
    const Colors& colors() const { return c_; }
    void set_alpha(float a) { alpha_ = a; }                                       // 之后画的一切再乘这个透明度，用于淡入淡出
    float alpha() const { return alpha_; }

    // 基本图形
    void fill(Rect r, float radius, std::uint32_t rgba);
    void border(Rect r, float radius, std::uint32_t rgba, float width = 1);       // 画在边缘以内，1 DIP 不发虚
    void rule(float x1, float x2, float y, std::uint32_t rgba);                    // 1 DIP 横线
    void vrule(float x, float y1, float y2, std::uint32_t rgba);
    void text(std::wstring_view s, const Text& t, Rect box, std::uint32_t rgba, Align a = Align::left, bool wrap = false);   // 单行放不下时末尾省略
    Size measure(std::wstring_view s, const Text& t, float max_width = 10000);
    void icon(std::string_view name, Rect box, std::uint32_t rgba, float size = size::icon, float stroke = 1.15f, float turn = 0);

    // 控件
    void button(Rect r, std::wstring_view label, Fill f, Feel s, std::string_view tail = {});
    void icon_button(Rect r, std::string_view name, Feel s, std::uint32_t rgba = 0, float glyph = size::icon, float turn = 0);
    void toggle(float x, float y, double on, Feel s, double color = -1, float grow = -1, float squeeze = -1);
    void check(float x, float y, double on, Feel s, float box = size::check, double color = -1);
    void radio(float x, float y, double on, Feel s);
    void combo(Rect r, std::wstring_view label, Feel s);
    void field(Rect r, std::wstring_view value, std::wstring_view hint, bool focused, bool error = false,
               bool secret = false, State s = State::rest, double emphasis = -1);
    void tab(Rect r, std::string_view glyph, std::wstring_view label, double selected, Feel state = {}, bool current = false, bool underline = true);   // selected 0–1。underline 为 false 时指示条由调用处单独画
    void pill(float x, float y, float w);                                         // 选项卡下的指示条
    void row_back(Rect r, double selected, Feel s);                                // 列表行、站、历史行的底
    void menu_item(Rect r, std::wstring_view label, std::wstring_view key, bool has_checks, bool checked, Feel s, std::string_view glyph = {});
    void link(Rect r, std::wstring_view label, Feel s, Align a = Align::left, const Text& t = kCaption);
    void card(Rect r);                                                            // 设置卡片：半透明底加一圈细边
    void card_row(Rect r, Feel s, bool first, bool last);                          // 整行可点时的底，首尾行跟着卡片的圆角
    void sheet_foot(Rect r, float radius);                                         // 对话框的按钮区：上边直、下面两角圆，顶上一条细线
    void step(float x, float y, int n);                                            // 步骤前的小圆圈数字
    void key_cap(Rect r, std::wstring_view label);
    void busy_bar(Rect r, double t);                                               // 不知道进度时来回走的细条，t 为秒
    void busy_ring(float cx, float cy, float radius, double t);
    void progress(Rect r, double value);
    void focus_ring(Rect r, float radius = size::control_radius);                 // 只在键盘操作时画
    void caption_glyph(int kind, float cx, float cy, std::uint32_t rgba);         // 0 最小化，1 最大化，2 还原，3 关闭。10 × 10，线落在整像素上
    void caption_bar(Rect r, std::wstring_view title, bool active, bool with_size_buttons, bool maximized, int hot = -1, bool pressed = false);
    void pip(float cx, float cy, Tone tone, bool unknown = false);                // 站前面的 6 DIP 小点
    void badge(float cx, float cy);

    // 连接线与展开
    void signal(const SignalLine& l, Pt origin, Tone tone, int focused_station = -1,
                std::span<const HistoryCut> cuts = {}, const std::array<double, 3>* emphasis = nullptr);
    void history_mark(Pt origin, double x, bool selected, bool dimmed);
    void tray(const TrayMark& m, Pt origin, std::uint32_t ink, double amplitude = 2.2);
    void tray_chevron(Pt center, double alpha, std::uint32_t ink, Edge edge);
    void flight(const FlightFrame& f, const SignalLine& l, Tone tone, std::uint32_t tray_ink,
                std::span<const HistoryCut> cuts = {});

private:
    void inset_shadow(Rect r, float depth, std::uint32_t rgba);
    std::map<std::pair<float, float>, ID2D1PathGeometry*> inset_paths_;
    ID2D1SolidColorBrush* brush(std::uint32_t rgba, float alpha = 1);
    void prepare_text();
    bool text_ready_ = false;
    IDWriteTextFormat* format(const Text& t);
    struct Glyph { ID2D1PathGeometry *stroke = nullptr, *fill = nullptr; };
    Glyph glyph(std::string_view name);
    ID2D1PathGeometry* polyline(const std::vector<Pt>& p, Pt at, double k = 1);
    void stroke(const std::vector<Pt>& p, Pt at, std::uint32_t rgba, float w, float alpha = 1, double k = 1, bool dotted = false);
    void history_stroke(std::span<const HistoryCut> cuts, const SignalLine& line, Pt origin, double scale,
                        std::uint32_t ink, float width);
    void disc(double x, double y, double r, std::uint32_t rgba, float alpha = 1);
    void ring(double x, double y, double r, std::uint32_t rgba, float w, float alpha = 1);

    float alpha_ = 1;
    ID2D1RenderTarget* rt_; IDWriteFactory* dw_; ID2D1Factory* d2_ = nullptr;
    Colors c_; bool dark_; Fonts f_; float ts_;
    ID2D1SolidColorBrush* b_ = nullptr; ID2D1StrokeStyle *round_ = nullptr, *dots_ = nullptr;
    IUnknown* fallback_ = nullptr; IDWriteTypography* digits_ = nullptr;
    std::map<std::string, IDWriteTextFormat*> formats_; std::map<std::string, Glyph, std::less<>> glyphs_;
};

std::uint32_t blend(std::uint32_t a, std::uint32_t b, double t);
// GDI EDIT children cannot sample the backdrop. Give both renderers one opaque fill.
inline std::uint32_t field_background(const Colors& c, bool focused) {
    if ((c.field & 255u) == 255u) return focused ? c.field_focus : c.field;
    // EDIT sits on the panel/card surface, not directly on the window's Mica base.
    if (focused) return c.field == kLight.field ? c.flyout : c.field_focus;
    return blend(c.flyout, c.field | 0xFFu, (c.field & 0xFFu) / 255.0);
}
/// 高对比主题：全部改用系统颜色，不混色、不透明。
Colors system_colors();
/// 换成用户的系统强调色。浅色传 UISettings 的 AccentDark1，深色传 AccentLight2；悬停、按下按 90%、80% 推出。
Colors with_accent(Colors base, std::uint32_t accent);

}  // namespace szu::design
