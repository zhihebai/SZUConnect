// Retained widget list rebuilt from the view model on every change, plus a layout builder.
// Pages describe content; paint(), hit testing, focus order and UI Automation read the same list.
#pragma once
#include <algorithm>
#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "canvas.hpp"
#include "theme.hpp"
#include "widget_motion.hpp"

namespace szu::app {

enum class Kind { panel, text, icon, button, toggle, radio, nav, chip, field, divider, spinner, signal };
enum class Role { none, text, heading, button, link, toggle, radio, tab, field, status, menu_item };
enum class ButtonStyle { primary, secondary, plain, link, tile };
enum class CompactControl {
    none, button, switch_left, switch_right, checkbox, radio, tab, list_row, combo,
    card,          // 一组设置行的底
    hairline,      // 行与行之间的细线
    glyph,         // 行首 20 DIP 图标，icon 填 szu_icons.inc 里 f. 开头的名字
    row_button,    // 整行可点，tone 填行尾图标
    switch_state,  // “开 / 关”加开关，靠右
    link,          // 文字链接，靠右
    pill,          // 选项卡指示条
    step,          // 步骤前的圆圈数字
    key_cap,       // 快捷键
    progress,      // 不确定进度的细条
    notice,        // 直连窗口的提示条底
    foot,          // 对话框底栏的底色
    menu_item,     // 菜单项，icon 填图标，detail 填快捷键，compact 表示左边留图标列
    menu_line,     // 菜单里的分隔线
    dialog,        // 对话框的底，detail 不用；下半部分由 dialog_foot 盖住
    dialog_foot    // 对话框的按钮区，下面两个角是圆的
};

struct Widget {
    Kind kind = Kind::panel;
    D2D1_RECT_F rect{};
    int layer = 0;
    bool scrolls = true;
    bool right_pane = false;
    std::wstring text, detail;
    TextStyle style = TextStyle::body;
    std::string color = "textPrimary";
    std::string fill, border;
    float radius = 0;
    std::string icon;
    std::string tone;
    ButtonStyle button = ButtonStyle::secondary;
    bool center = false;
    bool compact = false;     // compact segmented option, menu or checkbox
    std::string id;
    Role role = Role::none;
    std::wstring name;        // accessible name
    bool focusable = false;
    bool enabled = true;
    bool checked = false;
    std::string group;
    std::function<void()> action;
    std::function<void(int)> step;  // arrow keys inside a radio group (-1 / +1)
    bool live = false;        // UIA live region (status headline)
    bool secret = false;      // password field
    CompactControl control = CompactControl::none;
    WidgetLook look;          // 这一帧的动效数值，由 WidgetMotion 写入，绘制时只读
    std::string anchor;       // 所属的行或卡片。展开、收起时同一锚点的控件一起滑动
    bool first = false, last = false;   // 整行按钮在卡片里的位置，决定悬停底色跟哪几个圆角
    bool field_error = false;
};

struct Layer {
    float scroll = 0;
    float content_height = 0;
    D2D1_RECT_F viewport{};   // visible area of scrolled widgets in this layer
    bool modal = false;
    D2D1_RECT_F frame{};
};

struct Interaction {
    std::string hovered, pressed, focused;
};

class Scene {
public:
    float chrome_height = 0;
    bool flyout = false;
    bool guide_note = false;
    bool menu = false;        // 菜单浮层
    bool dialog = false;      // 独立的确认小窗
    float dialog_in = 1, smoke_in = 1;   // 窗口内对话框弹出的进度：0 刚出现，1 到位
    bool panel = false;       // 主面板，附着或拖成独立窗都用浅一档的内容色；工具窗用窗口底色
    bool resizing = false;
    bool paint_fields = false;   // 换页滑动时原生输入框先藏起来，由画面代画文字
    float scroll_hot = 0;     // 指针靠近滚动条时变粗，0–1
    D2D1_COLOR_F backdrop(const Palette& palette, bool translucent) const {
        if (palette.high_contrast) return palette.background;
        if (menu) return palette.role(translucent ? "panelMenuAcrylic" : "panelMenu");
        if (dialog) return palette.role(translucent ? "panelDialogAcrylic" : "panelDialog");
        if (guide_note && translucent) return palette.role("panelGuideAcrylic");
        if (flyout || panel) return palette.role(translucent ? "panelAcrylic" : "panelBackground");
        return translucent ? palette.role("panelToolAcrylic") : palette.background;
    }
    std::optional<motion::LineInput> signal_input;
    std::vector<Widget> widgets;
    std::vector<Layer> layers{Layer{}};
    std::optional<Layer> right_pane;
    float compact_fixed_header_min = 0;
    struct HistoryBar {
        float height = 0;   // Fixed strip above the left viewport, excluded from the list's scroll extent.
        float minimum = 0;  // Client height at which the strip pins; zero outside fixed-header history.
    } compact_history_bar;
    bool crosses_header_boundary(float from, float to) const noexcept {
        const auto crosses = [from, to](float threshold) {
            return threshold > 0 && (from >= threshold) != (to >= threshold);
        };
        return crosses(compact_fixed_header_min) || crosses(compact_history_bar.minimum);
    }
    float content_bottom() const noexcept {
        const auto& page = layers.front();
        const float left = page.viewport.top + page.content_height;
        return right_pane ? std::max(left, right_pane->viewport.top + right_pane->content_height) : left;
    }
    float compact_footer_height = 0, compact_footer_bottom = 0;
    std::size_t compact_footer_begin = 0, compact_footer_end = 0;
    struct StationGroup {
        std::size_t first_label = 0, first_control = 0, end = 0;
        float clearance = 0, bottom = 0, width = 0, offset = 0;
        bool hidden = false, transitioning = false;
        float content_height = 0;
    } compact_stations;
    std::vector<D2D1_RECT_F> station_origins;
    void reset_compact_stations() {
        compact_footer_height = compact_footer_bottom = 0;
        compact_footer_begin = compact_footer_end = 0;
        previous_stations = compact_stations;
        compact_stations = {};
        station_origins.clear();
    }
    StationGroup previous_stations;
    const Layer& pane(const Widget& w) const { return w.right_pane && right_pane ? *right_pane : layers[w.layer]; }
    Layer& pane(const Widget& w) { return w.right_pane && right_pane ? *right_pane : layers[w.layer]; }
    D2D1_RECT_F viewport(const Widget& w) const { return pane(w).viewport; }
    int top_layer() const { return static_cast<int>(layers.size()) - 1; }
    const Widget* find(const std::string& id) const;  // highest layer, then last in paint order; includes disabled widgets
    D2D1_POINT_2F sheet_center() const noexcept;
    float sheet_scale() const noexcept { return 1.f + .05f * (1.f - dialog_in); }
    float sheet_opacity() const noexcept { return std::min(1.f, dialog_in * 1.6f); }
    D2D1_RECT_F sheet_bounds(D2D1_RECT_F rect) const noexcept;
    D2D1_RECT_F visible_rect(const Widget& w) const;  // client DIPs, scroll applied
    bool contains_widget(const Widget& w, float x, float y) const;
    const Widget* field_at(float x, float y) const;
    float field_right_inset(const Widget& field) const;
    const Widget* hit(float x, float y) const;        // topmost enabled interactive widget of the top layer
    std::vector<const Widget*> focus_order() const;   // focusable widgets of the top layer, in reading order
    void clamp_scroll(int layer);
};

struct ButtonSpec {
    std::string id;
    std::wstring label;
    ButtonStyle style = ButtonStyle::secondary;
    std::function<void()> action;
    std::string icon;
    bool enabled = true;
};

struct ChipSpec {
    std::wstring text;
    std::string tone;
    std::string icon;   // tone icon: state is never carried by colour alone
    std::wstring name;  // accessible name (defaults to text)
    std::string id;
    std::function<void()> action;
    std::wstring label;  // result chip: quiet surface, semibold endpoint/site name
    std::wstring sizing_detail;
    bool reserve_action = false;
};

struct ResultChipLayout {
    D2D1_RECT_F visual, label, detail;
};
// Painting and offline checks share the status-first allocation inside result chips.
ResultChipLayout result_chip_layout(Canvas& canvas, const Widget& widget, const D2D1_RECT_F& rect);

struct RibbonCell {
    std::string id;
    std::string tone;   // success | warning
    std::wstring name;
    bool selected = false;
    std::function<void()> action;
};

struct Choice {
    std::wstring title, detail;
    std::string icon;
};

struct Tile {
    std::string id;
    std::string icon;
    std::wstring title, value, detail;
    std::wstring chip;
    std::string chip_tone;
    std::function<void()> action;
};

class Builder {
public:
    Builder(Scene& scene, Canvas& canvas, int layer, float left, float width, float top, bool scrolls = true);
    float y() const { return y_; }
    float left() const { return x_; }
    float width() const { return w_; }
    Scene& scene() { return scene_; }
    int layer() const { return layer_; }
    Canvas& canvas() { return canvas_; }
    void gap(float dy) { y_ += dy; }
    void set_y(float y) { y_ = y; }
    Widget& add(Widget w);
    friend Widget& add_signal_line(Builder& b, motion::LineInput input);

    float text(std::wstring_view text, TextStyle style, std::string color = "textSecondary", Role role = Role::text, std::string id = {});
    float text_at(std::wstring_view text, TextStyle style, std::string color, float x, float width, float y);
    void heading(std::wstring_view text, TextStyle style = TextStyle::title);
    void section(std::wstring_view title);
    void button(std::string id, std::wstring label, ButtonStyle style, std::function<void()> action, std::string icon = {},
                bool full = false, bool enabled = true);
    void icon_button(std::string id, std::wstring name, std::string icon, std::function<void()> action,
                     bool enabled = true, float height = 0);
    void menu_button(std::string id, std::wstring label, std::wstring name, std::function<void()> action, bool enabled = true);
    void buttons(std::vector<ButtonSpec> specs, bool stretch = false);
    void toggle(std::string id, std::wstring label, std::wstring detail, bool checked, std::function<void()> action, bool enabled = true,
                bool checkbox = false, TextStyle label_style = TextStyle::body);
    void choices(std::string group, std::vector<Choice> options, int selected, std::function<void(int)> select, bool enabled = true);
    void segmented(std::string group, std::wstring label, std::vector<std::wstring> options, int selected, std::function<void(int)> select, bool enabled = true, float max_width = 0);
    // Row/columns share the same retained widgets, hit targets and keyboard order.
    // Fixed widths reserve trailing controls; zero-width cells share remaining space.
    void row(std::vector<std::function<void(Builder&)>> cells, std::vector<float> widths, float gap = 8, float min_fill_width = 160);
    void columns(std::vector<std::function<void(Builder&)>> cells, float min_column_width = 240, float gap = 12);
    void status_header(std::string icon, std::string tone, std::wstring title, std::wstring detail,
                       std::wstring info_label = {}, std::function<void()> info_action = {});
    void selector_row(std::string group, std::wstring leading, std::vector<std::wstring> options, int selected,
                      std::function<void(int)> select, std::wstring info_label, std::function<void()> info_action,
                      bool enabled = true, float selector_width = 190);
    float field_height() const;
    void field(std::string id, std::wstring label, std::wstring hint, bool secret, bool show_label = true);
    void chip(std::wstring text, std::string tone, std::wstring name = {});
    // Flowing row of tone chips (wraps); each chip carries an icon.
    void chips(std::vector<ChipSpec> specs);
    // Title line with an optional ⓘ button at the right edge and an optional state badge before it.
    void title_row(std::string id, std::string icon, std::wstring title, TextStyle style, std::string text_color,
                   std::wstring info_label, std::function<void()> info_action, std::wstring badge = {},
                   std::string badge_tone = {}, std::string badge_icon = {}, bool compact = false);
    // One clickable cell per sample; the whole row shares the width.
    void ribbon(std::vector<RibbonCell> cells);
    void divider();
    void banner(std::string id, std::string tone, std::wstring title, std::wstring detail, std::wstring action_label,
                std::function<void()> action);
    void tiles(std::vector<Tile> tiles);
    void link(std::string id, std::wstring label, std::function<void()> action);
    void card_begin(std::string fill = "surface", std::string border = "border", float padding = 20, float radius = 14);
    void card_end();
    void icon_row(std::string icon, std::string color, std::wstring text, TextStyle style, std::string text_color, float icon_size = 20);
    float measure_button(const std::wstring& label, const std::string& icon);
    D2D1_SIZE_F measure_text(std::wstring_view text, TextStyle style, float width) { return canvas_.measure(text, style, width); }
    std::wstring widest_text(TextStyle style, std::initializer_list<std::wstring> candidates) { return canvas_.widest_text(style, candidates); }

private:
    Scene& scene_;
    Canvas& canvas_;
    int layer_;
    bool scrolls_;
    float x_, w_, y_;
    void metadata_text(std::wstring_view text);
    struct Card { std::size_t index; float x, w, padding; };
    std::vector<Card> cards_;
};

Widget& add_signal_line(Builder& b, motion::LineInput input);
void paint(Canvas& canvas, const Palette& palette, const Scene& scene, const Interaction& state, float width, float height, float spin, std::optional<D2D1_COLOR_F> background = std::nullopt, bool sheet_only = false);
D2D1_RECT_F inflate(const D2D1_RECT_F& r, float d);

}  // namespace szu::app
