#include "scene.hpp"
#include "szu_kit.hpp"
#include "compact_controls.hpp"

#include <algorithm>
#include <cmath>

#include "shared_tokens.hpp"

namespace szu::app {

D2D1_RECT_F inflate(const D2D1_RECT_F& r, float d) { return D2D1::RectF(r.left - d, r.top - d, r.right + d, r.bottom + d); }

Widget& add_signal_line(Builder& b, motion::LineInput input) {
    Widget signal;
    signal.kind = Kind::signal;
    signal.id = "home.signal";
    constexpr float height = design::size::line_area;
    const float width = b.left() * 2 + b.width();
    input.width = width;
    b.scene_.signal_input = std::move(input);
    signal.rect = D2D1::RectF(0, b.y(), width, b.y() + height);
    b.gap(height);
    return b.add(std::move(signal));
}

UINT Canvas::update_motion(const Scene& scene, bool visible, bool reduced) {
    const auto* signal = visible && scene.signal_input ? scene.find("home.signal") : nullptr;
    if (!signal || signal->layer != scene.top_layer()) {
        pointer_dirty_ = false;
        signal_bounds_ = {};
        signal_motion_.stop();
        return 0;
    }
    auto rect = scene.visible_rect(*signal);
    rect.bottom = rect.top + 60;
    if (signal->scrolls) {
        const auto view = scene.viewport(*signal);
        rect.left = std::max(rect.left, view.left);
        rect.top = std::max(rect.top, view.top);
        rect.right = std::min(rect.right, view.right);
        rect.bottom = std::min(rect.bottom, view.bottom);
    }
    const float scale = dpi_ / 96.0f;
    signal_bounds_ = {static_cast<LONG>(std::floor(rect.left * scale)), static_cast<LONG>(std::floor(rect.top * scale)),
                      static_cast<LONG>(std::ceil(rect.right * scale)), static_cast<LONG>(std::ceil(rect.bottom * scale))};
    const bool shown = !IsRectEmpty(&signal_bounds_);
    const auto interval = signal_motion_.update(*scene.signal_input, shown, reduced || limit_motion(), motion_clock());
    // X can move after the vertical spring has settled. No scheduled frame will repaint that change.
    if (pointer_dirty_ && !interval && shown && hwnd_ && window_target_) InvalidateRect(hwnd_, &signal_bounds_, FALSE);
    pointer_dirty_ = false;
    return interval;
}

namespace {
bool contains(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
constexpr float kTarget = tokens::kSizeMinTarget;  // 44 DIP minimum hit target
float field_visual_height(const Canvas& canvas) {
    return std::max(tokens::kSizeDesktopInputVisualHeight, canvas.line_height(TextStyle::body) + 2 * tokens::kSpaceXs);
}
}  // namespace

// ---------------- Scene ----------------
const Widget* Scene::find(const std::string& id) const {
    if (id.empty()) return nullptr;
    const Widget* found = nullptr;
    for (auto it = widgets.rbegin(); it != widgets.rend(); ++it)
        if (it->id == id && (!found || it->layer > found->layer)) found = &*it;
    return found;
}

D2D1_RECT_F Scene::visible_rect(const Widget& w) const {
    if (!w.scrolls || w.layer >= static_cast<int>(layers.size())) return w.rect;
    const float dy = pane(w).scroll;
    return D2D1::RectF(w.rect.left, w.rect.top - dy, w.rect.right, w.rect.bottom - dy);
}

D2D1_POINT_2F Scene::sheet_center() const noexcept {
    const auto& layer = layers.back();
    const auto& r = layer.frame.bottom > layer.frame.top ? layer.frame : layer.viewport;
    return {(r.left + r.right) / 2, (r.top + r.bottom) / 2};
}

D2D1_RECT_F Scene::sheet_bounds(D2D1_RECT_F r) const noexcept {
    if (!top_layer() || dialog_in >= 1) return r;
    const auto center = sheet_center();
    const auto zoom = sheet_scale();
    return {center.x + (r.left - center.x) * zoom, center.y + (r.top - center.y) * zoom,
            center.x + (r.right - center.x) * zoom, center.y + (r.bottom - center.y) * zoom};
}

bool Scene::contains_widget(const Widget& w, float x, float y) const {
    if (w.layer > 0 && w.layer == top_layer() && dialog_in < 1) {
        if (sheet_opacity() < .8f) return false;
        const auto center = sheet_center();
        x = center.x + (x - center.x) / sheet_scale();
        y = center.y + (y - center.y) / sheet_scale();
    }
    if (w.layer != top_layer() || (w.scrolls && !contains(viewport(w), x, y)) || w.look.alpha <= .004f)
        return false;
    if (!menu && !dialog && w.action && !w.look.readable(w.rect.bottom)) return false;
    return contains(visible_rect(w), x - w.look.dx, y - w.look.dy);
}

const Widget* Scene::hit(float x, float y) const {
    for (auto it = widgets.rbegin(); it != widgets.rend(); ++it) {
        if (it->action && it->enabled && contains_widget(*it, x, y)) return &*it;
    }
    return nullptr;
}

const Widget* Scene::field_at(float x, float y) const {
    for (auto it = widgets.rbegin(); it != widgets.rend(); ++it) {
        if (it->kind == Kind::field && it->focusable && it->enabled &&
            it->look.readable(it->rect.bottom) && contains_widget(*it, x, y)) return &*it;
    }
    return nullptr;
}

float Scene::field_right_inset(const Widget& field) const {
    const auto* eye = field.id == "account.password" ? find("account.show") : nullptr;
    const bool inset_eye = eye && eye->layer == field.layer && eye->rect.left < field.rect.right;
    if ((field.compact && field.id == "help.search") || inset_eye)
        return design::size::icon_button + 4.f;
    return field.compact ? design::size::field_pad : 12.f;
}

std::vector<const Widget*> Scene::focus_order() const {
    std::vector<const Widget*> out;
    const int top = top_layer();
    for (const Widget& w : widgets)
        if (w.layer == top && w.focusable && w.enabled) out.push_back(&w);
    return out;
}

void Scene::clamp_scroll(int layer) {
    const auto limit = [](Layer& l) {
        const float visible = std::max(0.0f, l.viewport.bottom - l.viewport.top);
        l.scroll = std::clamp(l.scroll, 0.0f, std::max(0.0f, l.content_height - visible));
    };
    limit(layers[static_cast<std::size_t>(layer)]);
    if (layer == 0 && right_pane) limit(*right_pane);
}

// ---------------- Builder ----------------
Builder::Builder(Scene& scene, Canvas& canvas, int layer, float left, float width, float top, bool scrolls)
    : scene_(scene), canvas_(canvas), layer_(layer), scrolls_(scrolls), x_(left), w_(width), y_(top) {}

Widget& Builder::add(Widget w) {
    w.layer = layer_;
    w.scrolls = scrolls_;
    scene_.widgets.push_back(std::move(w));
    return scene_.widgets.back();
}

float Builder::text(std::wstring_view text, TextStyle style, std::string color, Role role, std::string id) {
    if (text.empty()) return 0;
    const float h = canvas_.measure(text, style, w_).height;
    Widget w;
    w.kind = Kind::text;
    w.rect = D2D1::RectF(x_, y_, x_ + w_, y_ + h);
    w.text = std::wstring(text);
    w.style = style;
    w.color = std::move(color);
    w.role = role;
    w.name = w.text;
    w.id = std::move(id);
    add(std::move(w));
    y_ += h;
    return h;
}

float Builder::text_at(std::wstring_view text, TextStyle style, std::string color, float x, float width, float y) {
    const float h = canvas_.measure(text, style, width).height;
    Widget w;
    w.kind = Kind::text;
    w.rect = D2D1::RectF(x, y, x + width, y + h);
    w.text = std::wstring(text);
    w.style = style;
    w.color = std::move(color);
    w.role = Role::text;
    w.name = w.text;
    add(std::move(w));
    return h;
}

void Builder::heading(std::wstring_view text, TextStyle style) {
    this->text(text, style, "textPrimary", Role::heading);
    y_ += 12;
}

void Builder::section(std::wstring_view title) {
    y_ += 8;
    text(title, TextStyle::headline, "textPrimary", Role::heading);
    y_ += 8;
}

void Builder::icon_row(std::string icon, std::string color, std::wstring text, TextStyle style, std::string text_color, float icon_size) {
    const float text_x = x_ + icon_size + 10;
    const float h = std::max(icon_size, canvas_.measure(text, style, w_ - icon_size - 10).height);
    Widget i;
    i.kind = Kind::icon;
    i.icon = std::move(icon);
    i.color = std::move(color);
    const float line = canvas_.line_height(style);
    const float icon_top = y_ + std::max(0.0f, (std::min(h, line) - icon_size) / 2);
    i.rect = D2D1::RectF(x_, icon_top, x_ + icon_size, icon_top + icon_size);
    add(std::move(i));
    if (!text.empty()) text_at(text, style, std::move(text_color), text_x, std::max(0.0f, w_ - icon_size - 10), y_);
    y_ += h;
}

float Builder::measure_button(const std::wstring& label, const std::string& icon) {
    const float text_w = canvas_.measure(label, TextStyle::body_strong, 10000).width;
    return std::ceil(text_w) + 33 + (icon.empty() ? 0 : 26);
}

void Builder::button(std::string id, std::wstring label, ButtonStyle style, std::function<void()> action, std::string icon, bool full,
                     bool enabled) {
    const float width = full ? w_ : std::min(w_, measure_button(label, icon));
    const float height = std::max(kTarget, canvas_.measure(label, TextStyle::body_strong, std::max(8.0f, width - 32 - (icon.empty() ? 0 : 26))).height + 20);
    Widget w;
    w.kind = Kind::button;
    w.rect = D2D1::RectF(x_, y_, x_ + width, y_ + height);
    w.text = label;
    w.name = label;
    w.button = style;
    w.icon = std::move(icon);
    w.radius = style == ButtonStyle::link ? 0.0f : 10.0f;
    w.id = std::move(id);
    w.role = style == ButtonStyle::link ? Role::link : Role::button;
    w.focusable = true;
    w.enabled = enabled;
    w.action = std::move(action);
    add(std::move(w));
    y_ += height;
}

void Builder::icon_button(std::string id, std::wstring name, std::string icon, std::function<void()> action, bool enabled, float height) {
    height = std::max(kTarget, height);
    Widget w; w.kind = Kind::button; w.button = ButtonStyle::plain; w.icon = std::move(icon);
    w.rect = D2D1::RectF(x_, y_, x_ + std::min(w_, kTarget), y_ + height);
    w.id = std::move(id); w.name = std::move(name); w.role = Role::button;
    w.focusable = true; w.enabled = enabled; w.action = std::move(action);
    add(std::move(w)); y_ += height;
}

void Builder::menu_button(std::string id, std::wstring label, std::wstring name, std::function<void()> action, bool enabled) {
    const float height = std::max(kTarget, canvas_.measure(label, TextStyle::callout, std::max(8.0f, w_ - 30)).height + 12);
    Widget control; control.kind = Kind::button; control.button = ButtonStyle::secondary;
    control.rect = D2D1::RectF(x_, y_, x_ + w_, y_ + height);
    control.id = std::move(id); control.role = Role::button; control.compact = true; control.radius = tokens::kRadiusSmall;
    control.text = std::move(label); control.name = std::move(name);
    control.focusable = true; control.enabled = enabled; control.action = std::move(action);
    add(std::move(control)); y_ += height;
}

void Builder::buttons(std::vector<ButtonSpec> specs, bool stretch) {
    if (specs.empty()) return;
    const float gap = tokens::kSpaceS;
    std::vector<std::vector<std::size_t>> rows(1);
    std::vector<float> widths;
    float used = 0;
    for (std::size_t index = 0; index < specs.size(); ++index) {
        const float width = stretch ? w_ : std::min(w_, std::ceil(measure_button(specs[index].label, specs[index].icon)));
        if (!rows.back().empty() && (stretch || used + gap + width > w_ + 0.5f)) { rows.emplace_back(); used = 0; }
        used += (rows.back().empty() ? 0 : gap) + width;
        rows.back().push_back(index); widths.push_back(width);
    }
    // Keep a final secondary action with its neighbour rather than leaving a
    // lone small control below an otherwise crowded row.
    if (!stretch && rows.size() > 1 && rows.back().size() == 1) {
        auto& previous = rows[rows.size() - 2];
        if (previous.size() > 1 && widths[previous.back()] + gap + widths[rows.back().front()] <= w_ + 0.5f) {
            rows.back().insert(rows.back().begin(), previous.back()); previous.pop_back();
        }
    }
    float top = y_;
    for (const auto& row : rows) {
        float x = x_, row_h = 0;
        for (std::size_t index : row) {
            auto& spec = specs[index];
            const float bw = widths[index];
            const float inner = std::max(8.0f, bw - 32 - (spec.icon.empty() ? 0 : 26));
            const float bh = std::max(kTarget, canvas_.measure(spec.label, TextStyle::body_strong, inner).height + 20);
            Widget w;
            w.kind = Kind::button; w.rect = D2D1::RectF(x, top, x + bw, top + bh);
            w.text = spec.label; w.name = spec.label; w.button = spec.style; w.icon = spec.icon;
            w.radius = spec.style == ButtonStyle::link ? 0 : tokens::kRadiusMedium;
            w.id = spec.id; w.role = spec.style == ButtonStyle::link ? Role::link : Role::button;
            w.focusable = true; w.enabled = spec.enabled; w.action = spec.action;
            add(std::move(w)); x += bw + gap; row_h = std::max(row_h, bh);
        }
        top += row_h + gap;
    }
    y_ = top - gap;
}

void Builder::row(std::vector<std::function<void(Builder&)>> cells, std::vector<float> widths, float gap, float min_fill_width) {
    if (cells.empty() || cells.size() != widths.size()) return;
    float fixed = gap * static_cast<float>(cells.size() - 1); std::size_t flexible = 0;
    for (float width : widths) { if (width > 0) fixed += width; else ++flexible; }
    const float remaining = flexible ? (w_ - fixed) / static_cast<float>(flexible) : 0;
    if (fixed > w_ || (flexible && remaining < min_fill_width)) {
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (i) y_ += gap;
            Builder child(scene_, canvas_, layer_, x_, w_, y_, scrolls_);
            cells[i](child); y_ = child.y();
        }
        return;
    }
    float x = x_, bottom = y_;
    for (std::size_t i = 0; i < cells.size(); ++i) {
        const float width = widths[i] > 0 ? widths[i] : remaining;
        Builder child(scene_, canvas_, layer_, x, width, y_, scrolls_);
        cells[i](child); bottom = std::max(bottom, child.y()); x += width + gap;
    }
    y_ = bottom;
}

void Builder::columns(std::vector<std::function<void(Builder&)>> cells, float min_column_width, float gap) {
    if (cells.empty()) return;
    if ((w_ - gap * static_cast<float>(cells.size() - 1)) / static_cast<float>(cells.size()) < min_column_width) {
        for (std::size_t i = 0; i < cells.size(); ++i) {
            if (i) y_ += gap;
            Builder child(scene_, canvas_, layer_, x_, w_, y_, scrolls_);
            cells[i](child); y_ = child.y();
        }
    } else { const std::size_t count = cells.size(); row(std::move(cells), std::vector<float>(count, 0), gap); }
}

void Builder::toggle(std::string id, std::wstring label, std::wstring detail, bool checked, std::function<void()> action, bool enabled, bool checkbox,
                     TextStyle label_style) {
    const TextStyle style = checkbox ? TextStyle::callout : label_style;
    const float text_w = w_ - (checkbox ? 28 : 64);
    const float label_h = canvas_.measure(label, style, text_w).height;
    const float detail_h = detail.empty() ? 0 : canvas_.measure(detail, TextStyle::caption, text_w).height + 2;
    const float height = std::max(kTarget, label_h + detail_h + 16);
    Widget w;
    w.kind = Kind::toggle;
    w.compact = checkbox;
    w.style = style;
    w.rect = D2D1::RectF(x_, y_, x_ + w_, y_ + height);
    w.text = label;
    w.detail = detail;
    w.name = label;
    w.checked = checked;
    w.radius = 8;
    w.id = std::move(id);
    w.role = Role::toggle;
    w.focusable = true;
    w.enabled = enabled;
    w.action = std::move(action);
    add(std::move(w));
    y_ += height;
}

void Builder::choices(std::string group, std::vector<Choice> options, int selected, std::function<void(int)> select, bool enabled) {
    for (std::size_t i = 0; i < options.size(); ++i) {
        const Choice& c = options[i];
        const float text_w = w_ - 56;
        const float title_h = canvas_.measure(c.title, TextStyle::body_strong, text_w).height;
        const float detail_h = c.detail.empty() ? 0 : canvas_.measure(c.detail, TextStyle::caption, text_w).height + 2;
        const float height = std::max(56.0f, title_h + detail_h + 20);
        Widget w;
        w.kind = Kind::radio;
        w.rect = D2D1::RectF(x_, y_, x_ + w_, y_ + height);
        w.text = c.title;
        w.detail = c.detail;
        w.icon = c.icon;
        w.name = c.title;
        w.checked = static_cast<int>(i) == selected;
        w.radius = 10;
        w.id = group + "." + std::to_string(i);
        w.group = group;
        w.role = Role::radio;
        w.focusable = true;
        w.enabled = enabled;
        const int index = static_cast<int>(i);
        const int count = static_cast<int>(options.size());
        w.action = [select, index] { select(index); };
        w.step = [select, index, count](int delta) { select((index + delta + count) % count); };
        add(std::move(w));
        y_ += height + 8;
    }
    if (!options.empty()) y_ -= 8;
}

void Builder::segmented(std::string group, std::wstring label, std::vector<std::wstring> options, int selected,
                        std::function<void(int)> select, bool enabled, float max_width) {
    if (options.empty()) return;
    if (!label.empty()) { text(label, TextStyle::callout, "textSecondary"); y_ += tokens::kSpaceXs; }
    float option_width = kTarget;
    for (const auto& label_text : options) option_width = std::max(option_width, canvas_.measure(label_text, TextStyle::body_strong, 10000).width + 24);
    const float desired = max_width > 0 ? max_width : option_width * static_cast<float>(options.size()) + 8;
    const float width = std::min(w_, desired), cell = (width - 8) / static_cast<float>(options.size());
    float height = kTarget;
    for (const auto& label_text : options) height = std::max(height, canvas_.measure(label_text, TextStyle::body_strong, std::max(8.0f, cell - 8)).height + 16);
    Widget frame; frame.kind = Kind::panel; frame.rect = D2D1::RectF(x_, y_, x_ + width, y_ + height);
    const float visual_inset = std::min(8.0f, (height - tokens::kSizeDesktopPickerVisualHeight) / 2);
    frame.rect.top += visual_inset; frame.rect.bottom -= visual_inset;
    frame.fill = "surfacePressed"; frame.radius = tokens::kRadiusSmall;
    add(std::move(frame));
    for (std::size_t i = 0; i < options.size(); ++i) {
        Widget w; w.kind = Kind::radio; w.compact = true;
        w.rect = D2D1::RectF(x_ + 4 + cell * static_cast<float>(i), y_, x_ + 4 + cell * static_cast<float>(i + 1), y_ + height);
        w.text = options[i]; w.name = label.empty() ? options[i] : label + L"：" + options[i];
        w.checked = static_cast<int>(i) == selected; w.radius = tokens::kRadiusSmall;
        w.id = group + "." + std::to_string(i); w.group = group; w.role = Role::radio;
        w.focusable = true; w.enabled = enabled;
        const int index = static_cast<int>(i), count = static_cast<int>(options.size());
        w.action = [select, index] { select(index); };
        w.step = [select, index, count](int delta) { select((index + delta + count) % count); };
        add(std::move(w));
    }
    y_ += height;
}

void Builder::status_header(std::string icon, std::string tone, std::wstring title, std::wstring detail,
                            std::wstring info_label, std::function<void()> info_action) {
    constexpr float diameter = 56;
    const float text_x = x_ + diameter + tokens::kSpaceL;
    const float text_width = std::max(40.0f, w_ - diameter - tokens::kSpaceL - (info_action ? kTarget + 4 : 0));
    const auto title_size = canvas_.measure(title, TextStyle::hero, text_width);
    const float title_h = title_size.height;
    const float detail_width = std::max(40.0f, w_ - diameter - tokens::kSpaceL);
    const float detail_h = detail.empty() ? 0 : canvas_.measure(detail, TextStyle::callout, detail_width).height;
    const float height = std::max(diameter, title_h + (detail.empty() ? 0 : 4 + detail_h));
    Widget circle; circle.kind = Kind::panel; circle.fill = tone + "Surface"; circle.radius = diameter / 2;
    circle.rect = D2D1::RectF(x_, y_ + (height - diameter) / 2, x_ + diameter, y_ + (height + diameter) / 2); add(std::move(circle));
    Widget glyph; glyph.kind = Kind::icon; glyph.icon = std::move(icon); glyph.color = tone;
    glyph.rect = D2D1::RectF(x_ + 14, y_ + height / 2 - 14, x_ + 42, y_ + height / 2 + 14); add(std::move(glyph));
    const float top = y_ + (height - title_h - (detail.empty() ? 0 : detail_h + 4)) / 2;
    const std::size_t title_index = scene_.widgets.size();
    text_at(title, TextStyle::hero, "textPrimary", text_x, text_width, top);
    scene_.widgets[title_index].role = Role::heading; scene_.widgets[title_index].id = "status.headline";
    if (!detail.empty()) text_at(detail, TextStyle::callout, "textSecondary", text_x, detail_width, top + title_h + 4);
    if (info_action) {
        Widget info; info.kind = Kind::button; info.button = ButtonStyle::plain; info.icon = "info";
        const float info_x = std::min(x_ + w_ - kTarget, text_x + std::min(text_width, title_size.width) - tokens::kSpaceXxs);
        const float info_y = top + (std::min(title_h, canvas_.line_height(TextStyle::hero)) - kTarget) / 2;
        info.rect = D2D1::RectF(info_x, info_y, info_x + kTarget, info_y + kTarget);
        info.id = "status.meta.info"; info.name = std::move(info_label); info.role = Role::button;
        info.focusable = true; info.action = std::move(info_action); add(std::move(info));
    }
    y_ += height;
}

void Builder::selector_row(std::string group, std::wstring leading, std::vector<std::wstring> options, int selected,
                           std::function<void(int)> select, std::wstring info_label, std::function<void()> info_action,
                           bool enabled, float selector_width) {
    // The picker stays left aligned on its own row at every window width.
    // Large text can widen it without moving it beside the metadata.
    float option_width = 0;
    for (const auto& label : options) option_width = std::max(option_width, canvas_.measure(label, TextStyle::body_strong, 10000).width + 16);
    selector_width = std::max(selector_width, option_width * static_cast<float>(options.size()) + 8);
    const float picker_width = std::max(1.0f, std::min(selector_width, w_ - kTarget - 8));
    const float cell_width = (picker_width - 8) / static_cast<float>(std::max<std::size_t>(1, options.size()));
    float picker_height = kTarget;
    for (const auto& label : options)
        picker_height = std::max(picker_height, canvas_.measure(label, TextStyle::body_strong, std::max(8.0f, cell_width - 8)).height + 16);
    const auto info = [group, info_label, info_action, picker_height](Builder& b) {
        b.gap((picker_height - kTarget) / 2);
        Widget w; w.kind = Kind::button; w.button = ButtonStyle::plain; w.icon = "info";
        w.rect = D2D1::RectF(b.x_, b.y_, b.x_ + kTarget, b.y_ + kTarget);
        w.id = group + ".row.info"; w.name = info_label; w.role = Role::button;
        w.focusable = true; w.action = info_action; b.add(std::move(w)); b.y_ += kTarget;
    };
    const auto selector = [group, options, selected, select, enabled, selector_width](Builder& b) {
        b.segmented(group, L"", options, selected, select, enabled, selector_width);
    };
    if (!leading.empty()) {
        metadata_text(leading);
        gap(tokens::kSpaceS);
    }
    row({selector, info}, {picker_width, kTarget}, 8);
}

void Builder::metadata_text(std::wstring_view value) {
    constexpr std::wstring_view separator = L"　";
    if (value.find(separator) == std::wstring_view::npos) { text(value, TextStyle::caption, "textSecondary"); return; }
    const float separator_width = std::ceil(canvas_.measure(separator, TextStyle::caption, 10000).width);
    float x = x_, top = y_, row_height = 0;
    std::size_t start = 0;
    while (start < value.size()) {
        const auto end = value.find(separator, start);
        const auto atom = value.substr(start, end == std::wstring_view::npos ? value.size() - start : end - start);
        const float natural = std::ceil(canvas_.measure(atom, TextStyle::caption, 10000).width) + 1;
        const float width = std::min(w_, natural);
        if (x > x_ && x + separator_width + width > x_ + w_ + 0.5f) {
            x = x_; top += row_height; row_height = 0;
        }
        if (x > x_) {
            row_height = std::max(row_height, text_at(separator, TextStyle::caption, "textSecondary", x, separator_width, top));
            x += separator_width;
        }
        row_height = std::max(row_height, text_at(atom, TextStyle::caption, "textSecondary", x, width, top));
        x += width;
        if (end == std::wstring_view::npos) break;
        start = end + separator.size();
    }
    y_ = top + row_height;
}

float Builder::field_height() const {
    return std::max(kTarget, std::ceil(field_visual_height(canvas_)));
}

void Builder::field(std::string id, std::wstring label, std::wstring hint, bool secret, bool show_label) {
    if (show_label && !label.empty()) { text(label, TextStyle::body_strong, "textPrimary"); y_ += 6; }
    const float height = field_height();
    Widget w;
    w.kind = Kind::field;
    w.rect = D2D1::RectF(x_, y_, x_ + w_, y_ + height);
    w.radius = 8;
    w.id = std::move(id);
    w.role = Role::field;
    w.name = label;
    w.secret = secret;
    w.focusable = true;
    add(std::move(w));
    y_ += height;
    if (!hint.empty()) {
        y_ += 4;
        text(hint, TextStyle::caption, "textTertiary");
    }
}

void Builder::chip(std::wstring text, std::string tone, std::wstring name) {
    const float tw = canvas_.measure(text, TextStyle::caption, 10000).width;
    Widget w;
    w.kind = Kind::chip;
    w.rect = D2D1::RectF(x_, y_, x_ + tw + 20, y_ + 24);
    w.text = std::move(text);
    w.tone = std::move(tone);
    w.role = Role::text;
    w.name = name.empty() ? w.text : name;
    add(std::move(w));
    y_ += 24;
}

void Builder::chips(std::vector<ChipSpec> specs) {
    if (specs.empty()) return;
    const float gap = tokens::kSpaceS;
    std::vector<Widget> items;
    items.reserve(specs.size());
    float row_h = 0;
    bool target_rows = false;
    for (auto& spec : specs) {
        const float leading = spec.icon.empty() ? 20.0f : 34.0f;
        const float trailing = spec.action || spec.reserve_action ? 27.0f : 6.0f;
        const auto value = spec.label.empty() ? L"" : spec.text.substr(spec.label.size() + 1);
        const float value_width = std::max(canvas_.measure(value, TextStyle::caption, 10000).width,
            canvas_.measure(spec.sizing_detail, TextStyle::caption, 10000).width);
        const float natural = spec.label.empty() ? canvas_.measure(spec.text, TextStyle::caption, 10000).width + leading + trailing :
            canvas_.measure(spec.label, TextStyle::caption_strong, 10000).width + 6 + value_width + leading + trailing;
        const float cw = std::min(w_, std::min(300.0f, std::ceil(natural)));
        const float text_height = spec.label.empty()
            ? canvas_.measure(spec.text, TextStyle::caption, std::max(8.0f, cw - leading - trailing)).height + 12
            : std::max(canvas_.line_height(TextStyle::caption), canvas_.line_height(TextStyle::caption_strong)) + 8;
        const float height = std::max(spec.action || !spec.label.empty() ? kTarget : tokens::kSizeChipHeight, text_height);
        Widget w; w.kind = Kind::chip; w.rect = D2D1::RectF(0, 0, cw, height);
        w.text = std::move(spec.text); w.tone = std::move(spec.tone); w.icon = std::move(spec.icon);
        if (!spec.label.empty()) { w.compact = true; w.text = std::move(spec.label); w.detail = value; }
        w.role = spec.action ? Role::button : Role::text; w.id = std::move(spec.id);
        w.focusable = !!spec.action; w.action = std::move(spec.action); w.radius = height / 2;
        w.name = spec.name.empty() ? w.text : spec.name;
        row_h = std::max(row_h, height);
        target_rows = target_rows || !!w.action || w.compact;
        items.push_back(std::move(w));
    }
    // Shared row height aligns the painted labels and keeps every hit target disjoint.
    // Result rows retain their target padding while checks are running.
    const float row_gap = target_rows ? 0.0f : gap;
    std::vector<std::vector<std::size_t>> rows(1);
    float used = 0;
    for (std::size_t index = 0; index < items.size(); ++index) {
        const float width = items[index].rect.right;
        if (!rows.back().empty() && used + gap + width > w_ + 0.5f) { rows.emplace_back(); used = 0; }
        used += (rows.back().empty() ? 0 : gap) + width;
        rows.back().push_back(index);
    }
    if (rows.size() > 1 && rows.back().size() == 1) {
        auto& previous = rows[rows.size() - 2];
        if (previous.size() > 2 && items[previous.back()].rect.right + gap + items[rows.back().front()].rect.right <= w_ + 0.5f) {
            rows.back().insert(rows.back().begin(), previous.back());
            previous.pop_back();
        }
    }
    float top = y_;
    for (const auto& row : rows) {
        float x = x_;
        for (const auto index : row) {
            auto& item = items[index];
            const float width = item.rect.right;
            item.rect = D2D1::RectF(x, top, x + width, top + row_h);
            add(std::move(item));
            x += width + gap;
        }
        top += row_h + row_gap;
    }
    y_ = top - row_gap;
}

void Builder::title_row(std::string id, std::string icon, std::wstring title, TextStyle style, std::string text_color,
                        std::wstring info_label, std::function<void()> info_action, std::wstring badge, std::string badge_tone,
                        std::string badge_icon, bool compact) {
    const float icon_size = 18, gap = 8;
    const float title_x = x_ + (icon.empty() ? 0 : icon_size + gap);
    const float right = x_ + w_ - (!compact && info_action ? kTarget + 4 : 0);
    const float info_gap = compact ? -tokens::kSpaceXxs : tokens::kSpaceXs;
    const float title_available = right - title_x - (compact && info_action ? kTarget + info_gap : 0);
    const float badge_extra = badge_icon.empty() ? 20.0f : 42.0f;
    const float badge_natural = badge.empty() ? 0 : canvas_.measure(badge, TextStyle::caption, 10000).width + badge_extra;
    const float natural_title = std::ceil(canvas_.measure(title, style, 10000).width) + 1;
    const bool separate_badge = !badge.empty() && title_available < natural_title + badge_natural + (compact ? gap : 16);
    const float badge_width = std::min(std::max(40.0f, compact ? right - title_x : title_available), badge_natural);
    const float text_width = std::min(natural_title, std::max(40.0f, title_available - (!badge.empty() && !separate_badge ? badge_width + gap : 0)));
    const auto title_size = canvas_.measure(title, style, text_width);
    const float title_h = title_size.height;
    const float badge_h = badge.empty() ? 0 : std::max(28.0f, canvas_.measure(badge, TextStyle::caption, std::max(8.0f, badge_width - badge_extra)).height + 10);
    // The 44-DIP information target can extend into the card's padding; it does
    // not need to inflate the title's visual line. Callers leave 8 DIPs before
    // the next interactive row, so those targets remain disjoint.
    const float row_h = std::max(compact ? tokens::kSizeWindowsSectionTitleVisualHeight : kTarget, std::max(title_h, separate_badge ? 0.0f : badge_h));
    if (!icon.empty()) {
        Widget i; i.kind = Kind::icon; i.icon = std::move(icon); i.color = "accent";
        i.rect = D2D1::RectF(x_, y_ + (row_h - icon_size) / 2, x_ + icon_size, y_ + (row_h + icon_size) / 2); add(std::move(i));
    }
    Widget t; t.kind = Kind::text; t.rect = D2D1::RectF(title_x, y_ + (row_h - title_h) / 2, title_x + text_width, y_ + (row_h + title_h) / 2);
    t.text = title; t.style = style; t.color = std::move(text_color); t.role = Role::heading; t.name = title; t.id = id; add(std::move(t));
    if (info_action) {
        Widget w; w.kind = Kind::button; w.button = ButtonStyle::plain; w.icon = "info"; w.radius = 10;
        const float info_x = id == "home.network" ? x_ + w_ - kTarget : std::min(x_ + w_ - kTarget, title_x + text_width + info_gap);
        const float info_top = y_ + (row_h - title_h) / 2 + (std::min(title_h, canvas_.line_height(style)) - kTarget) / 2;
        w.rect = D2D1::RectF(info_x, info_top, info_x + kTarget, info_top + kTarget);
        w.id = id.empty() ? "info" : id + ".info"; w.name = std::move(info_label); w.role = Role::button; w.focusable = true;
        w.action = std::move(info_action); add(std::move(w));
    }
    if (!badge.empty()) {
        const float badge_x = separate_badge ? title_x : right - badge_width;
        const float badge_y = separate_badge ? y_ + row_h + 4 : y_ + (row_h - badge_h) / 2;
        Widget w; w.kind = Kind::chip; w.rect = D2D1::RectF(badge_x, badge_y, badge_x + badge_width, badge_y + badge_h);
        w.text = std::move(badge); w.name = w.text; w.tone = std::move(badge_tone); w.icon = std::move(badge_icon); w.role = Role::text; add(std::move(w));
    }
    y_ += row_h + (separate_badge ? badge_h + 4 : 0);
}

void Builder::ribbon(std::vector<RibbonCell> cells) {
    if (cells.empty() || !std::isfinite(w_) || w_ <= 0) return;
    const float height = 28;
    const float n = static_cast<float>(cells.size());
    // Keep the normal spacing, reducing it only when a very narrow viewport
    // needs more room for the samples themselves. Every sample shares the row.
    const float gap = std::min(3.0f, w_ / (2 * n));
    const float cw = (w_ - gap * (n - 1)) / n;
    for (std::size_t index = 0; index < cells.size(); ++index) {
        auto& cell = cells[index];
        const float x = x_ + static_cast<float>(index) * (cw + gap);
        Widget w;
        w.kind = Kind::panel;
        w.rect = D2D1::RectF(x, y_, index + 1 == cells.size() ? x_ + w_ : x + cw, y_ + height);
        w.fill = cell.tone;  // tone names are palette roles
        w.border = cell.selected ? "selectionFill" : "";
        w.checked = cell.selected;
        w.radius = 4;
        w.id = std::move(cell.id);
        w.name = std::move(cell.name);
        w.role = Role::button;
        w.focusable = true;
        w.action = std::move(cell.action);
        add(std::move(w));
    }
    y_ += height;
}

void Builder::divider() {
    Widget w;
    w.kind = Kind::divider;
    w.rect = D2D1::RectF(x_, y_ + 8, x_ + w_, y_ + 9);
    add(std::move(w));
    y_ += 17;
}

void Builder::banner(std::string id, std::string tone, std::wstring title, std::wstring detail, std::wstring action_label,
                     std::function<void()> action) {
    card_begin(tone + "Surface", "", 16, 12);
    const float start = y_;
    const float text_x = x_ + 30;
    const float text_w = w_ - 30;
    Widget icon;
    icon.kind = Kind::icon;
    icon.icon = std::string(tone == "danger" ? "alert-triangle" : tone == "warning" ? "alert-triangle" : "info");
    icon.color = tone;
    icon.rect = D2D1::RectF(x_, y_ + 1, x_ + 20, y_ + 21);
    add(std::move(icon));
    y_ += text_at(title, TextStyle::body_strong, "textPrimary", text_x, text_w, y_);
    if (!detail.empty()) y_ += 2 + text_at(detail, TextStyle::callout, "textSecondary", text_x, text_w, y_ + 2);
    if (action && !action_label.empty()) {
        y_ += 10;
        const float save_x = x_, save_w = w_;
        x_ = text_x;
        w_ = text_w;
        button(std::move(id), std::move(action_label), ButtonStyle::secondary, std::move(action));
        x_ = save_x;
        w_ = save_w;
    }
    (void)start;
    card_end();
}

void Builder::tiles(std::vector<Tile> tiles) {
    const float gap = 12;
    const int columns = std::clamp(static_cast<int>((w_ + gap) / (tokens::kSizeTileMinWidth + gap)), 1, 3);
    const float tile_w = (w_ - gap * static_cast<float>(columns - 1)) / static_cast<float>(columns);
    std::size_t index = 0;
    while (index < tiles.size()) {
        const std::size_t row_end = std::min(tiles.size(), index + static_cast<std::size_t>(columns));
        float row_h = 0;
        std::vector<float> heights;
        for (std::size_t i = index; i < row_end; ++i) {
            const Tile& t = tiles[i];
            const float inner = tile_w - 32;
            float h = 16 + 22 + 8 + canvas_.measure(t.title, TextStyle::headline, inner).height;
            if (!t.chip.empty()) h += 8 + 24;
            if (!t.value.empty()) h += 6 + canvas_.measure(t.value, TextStyle::body, inner).height;
            if (!t.detail.empty()) h += 4 + canvas_.measure(t.detail, TextStyle::caption, inner).height;
            h += 16;
            heights.push_back(h);
            row_h = std::max(row_h, h);
        }
        for (std::size_t i = index; i < row_end; ++i) {
            Tile& t = tiles[i];
            const float tx = x_ + static_cast<float>(i - index) * (tile_w + gap);
            Widget card;
            card.kind = Kind::button;
            card.button = ButtonStyle::tile;
            card.rect = D2D1::RectF(tx, y_, tx + tile_w, y_ + row_h);
            card.radius = 14;
            card.id = t.id;
            card.role = Role::button;
            card.name = t.title + L"：" + (t.chip.empty() ? L"" : t.chip + L"，") + t.value + (t.detail.empty() ? L"" : L"，" + t.detail);
            card.focusable = true;
            card.action = t.action;
            add(std::move(card));
            float cy = y_ + 16;
            const float inner_x = tx + 16, inner = tile_w - 32;
            Widget icon;
            icon.kind = Kind::icon;
            icon.icon = t.icon;
            icon.color = "accent";
            icon.rect = D2D1::RectF(inner_x, cy, inner_x + 22, cy + 22);
            add(std::move(icon));
            Widget chevron;
            chevron.kind = Kind::icon;
            chevron.icon = "chevron-right";
            chevron.color = "textTertiary";
            chevron.rect = D2D1::RectF(tx + tile_w - 16 - 18, cy + 2, tx + tile_w - 16, cy + 20);
            add(std::move(chevron));
            cy += 22 + 8;
            cy += text_at(t.title, TextStyle::headline, "textPrimary", inner_x, inner, cy);
            if (!t.chip.empty()) {
                cy += 8;
                const float save_x = x_, save_y = y_;
                x_ = inner_x;
                y_ = cy;
                chip(t.chip, t.chip_tone);
                x_ = save_x;
                y_ = save_y;
                cy += 24;
            }
            if (!t.value.empty()) cy += 6 + text_at(t.value, TextStyle::body, "textPrimary", inner_x, inner, cy + 6);
            if (!t.detail.empty()) cy += 4 + text_at(t.detail, TextStyle::caption, "textSecondary", inner_x, inner, cy + 4);
        }
        y_ += row_h;
        index = row_end;
        if (index < tiles.size()) y_ += gap;
    }
}

void Builder::link(std::string id, std::wstring label, std::function<void()> action) {
    const float bw = std::min(w_, std::ceil(canvas_.measure(label, TextStyle::body, 10000).width) + 27);
    const float height = std::max(kTarget, std::ceil(canvas_.measure(label, TextStyle::body, std::max(10.0f, bw - 26)).height) + 12.0f);
    Widget w;
    w.kind = Kind::button;
    w.button = ButtonStyle::link;
    w.rect = D2D1::RectF(x_, y_, x_ + bw, y_ + height);
    w.text = label;
    w.name = label;
    w.icon = "external-link";
    w.id = std::move(id);
    w.role = Role::link;
    w.focusable = true;
    w.action = std::move(action);
    add(std::move(w));
    y_ += height;
}

void Builder::card_begin(std::string fill, std::string border, float padding, float radius) {
    Widget w;
    w.kind = Kind::panel;
    w.rect = D2D1::RectF(x_, y_, x_ + w_, y_);
    w.fill = std::move(fill);
    w.border = std::move(border);
    w.radius = radius;
    add(std::move(w));
    cards_.push_back(Card{scene_.widgets.size() - 1, x_, w_, padding});
    x_ += padding;
    w_ -= 2 * padding;
    y_ += padding;
}

void Builder::card_end() {
    if (cards_.empty()) return;
    const Card card = cards_.back();
    cards_.pop_back();
    y_ += card.padding;
    scene_.widgets[card.index].rect.bottom = y_;
    x_ = card.x;
    w_ = card.w;
}

ResultChipLayout result_chip_layout(Canvas& canvas, const Widget& widget, const D2D1_RECT_F& rect) {
    const float visual_height = std::min(rect.bottom - rect.top, std::max(tokens::kSizeChipHeight,
        std::max(canvas.line_height(TextStyle::caption), canvas.line_height(TextStyle::caption_strong)) + 8));
    const float cy = (rect.top + rect.bottom) / 2;
    const auto visual = D2D1::RectF(rect.left, cy - visual_height / 2, rect.right, cy + visual_height / 2);
    const float left = std::min(visual.right, visual.left + (widget.icon.empty() ? 10.0f : 28.0f));
    const float right = std::max(left, visual.right - (widget.action ? 27.0f : 6.0f));
    const float available = right - left;
    // Preserve the result before allocating space to the arbitrary website name.
    const float detail_width = std::min(available, canvas.measure(widget.detail, TextStyle::caption, 10000).width);
    const float gap = widget.detail.empty() ? 0.0f : std::min(6.0f, std::max(0.0f, available - detail_width));
    const float label_width = std::min(std::max(0.0f, available - detail_width - gap),
        canvas.measure(widget.text, TextStyle::caption_strong, 10000).width);
    const float detail_left = left + label_width + gap;
    return {visual, D2D1::RectF(left, visual.top, left + label_width, visual.bottom),
        D2D1::RectF(detail_left, visual.top, right, visual.bottom)};
}

// ---------------- painting ----------------
namespace {

D2D1_COLOR_F with_alpha(D2D1_COLOR_F c, float a) {
    c.a *= a;
    return c;
}

bool info_button(const Widget& w) {
    return w.kind == Kind::button && w.button == ButtonStyle::plain && !w.compact && w.text.empty() && w.icon == "info";
}

D2D1_RECT_F centered_square(const D2D1_RECT_F& r, float size) {
    const float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    return D2D1::RectF(cx - size / 2, cy - size / 2, cx + size / 2, cy + size / 2);
}

struct VisualState {
    bool hovered, pressed, focused;
};

void draw(Canvas& c, const Palette& p, const Widget& w, const D2D1_RECT_F& r, const VisualState& s, float spin,
          const Scene& scene) {
    const bool hover = s.hovered;
    const bool pressed = s.pressed;
    if (w.control != CompactControl::none && draw_home_control(c, p, w, r, hover, pressed, spin)) return;
    const float alpha = w.enabled ? 1.0f : 0.45f;
    switch (w.kind) {
        case Kind::panel:
            if (!w.fill.empty()) c.fill_round(r, w.radius, p.role(w.fill));
            if (w.id == "tutorial.target" && !w.border.empty() && !p.high_contrast)
                c.stroke_round(r, w.radius, with_alpha(p.accent, .72f), 1.f);
            else if (!w.border.empty()) c.stroke_round(r, w.radius, p.role(w.border), w.checked ? 2.0f : 1.0f);
            break;
        case Kind::text: {
            auto ink = p.role(w.color);
            if (p.glass_ink && w.color == "accent")
                ink = D2D1::ColorF(p.glass_link >> 8);
            if (!p.high_contrast && (w.color == "warning" || w.color == "danger" || w.color == "success")) {
                const auto& colors = c.kit(p).colors();
                const auto color = w.color == "warning" ? colors.warn_text :
                                   w.color == "danger" ? colors.bad_text : colors.ok_text;
                ink = D2D1::ColorF(color >> 8, (color & 255u) / 255.f);
            }
            if (w.compact && !w.center) c.text_single_line(w.text, w.style, r, ink);
            else c.text(w.text, w.style, r, ink, w.center);
            break;
        }
        case Kind::icon:
            if (w.icon == "appBrand") c.app_icon(r);
            else c.icon(w.icon, r, with_alpha(p.role(w.color), alpha));  // tone names are palette roles too
            break;
        case Kind::signal:
            if (scene.signal_input) c.signal(*scene.signal_input, r, p);
            break;
        case Kind::spinner:
            c.icon("loader", r, p.role(w.color), spin);
            break;
        case Kind::divider:
            c.line(r.left, r.top, r.right, r.top, p.border, 1.0f);
            break;
        case Kind::chip: {
            if (w.compact) {
                const auto layout = result_chip_layout(c, w, r);
                const float cy = (layout.visual.top + layout.visual.bottom) / 2;
                c.fill_round(layout.visual, (layout.visual.bottom - layout.visual.top) / 2, p.surface_muted);
                if (w.action && hover) c.stroke_round(layout.visual, (layout.visual.bottom - layout.visual.top) / 2, p.border_strong, 1.0f);
                if (!w.icon.empty()) c.icon(w.icon, D2D1::RectF(r.left + 9, cy - 7, r.left + 23, cy + 7), p.tone(w.tone));
                c.text_single_line(w.text, TextStyle::caption_strong, layout.label, p.text_primary);
                c.text_single_line(w.detail, TextStyle::caption, layout.detail, p.text_secondary);
                if (w.action) c.icon("info", D2D1::RectF(r.right - 22, cy - 7, r.right - 8, cy + 7), p.text_secondary);
                break;
            }
            const float h = r.bottom - r.top;
            c.fill_round(r, h / 2, p.tone_surface(w.tone));
            if (w.action && hover) c.stroke_round(r, h / 2, p.border_strong, 1.0f);
            const float text_right = r.right - (w.action ? 27.0f : 6.0f);
            if (!w.icon.empty()) {
                const float cy = (r.top + r.bottom) / 2;
                c.icon(w.icon, D2D1::RectF(r.left + 9, cy - 7, r.left + 23, cy + 7), p.tone(w.tone));
                const auto style = TextStyle::caption;
                const float name_w = std::min(text_right - r.left - 28, c.measure(w.text, style, 10000).width);
                const float th = c.measure(w.text, style, std::max(8.0f, name_w)).height;
                c.text(w.text, style, D2D1::RectF(r.left + 28, cy - th / 2, text_right, cy + th / 2), p.text_primary, false);
            } else {
                c.text(w.text, TextStyle::caption, D2D1::RectF(r.left, r.top + 4, r.right, r.bottom), p.tone(w.tone), true);
            }
            if (w.action) {
                const float cy = (r.top + r.bottom) / 2;
                c.icon("info", D2D1::RectF(r.right - 22, cy - 7, r.right - 8, cy + 7), p.text_secondary);
            }
            break;
        }
        case Kind::nav: {
            const auto style = w.checked ? TextStyle::body_strong : TextStyle::body;
            const float padding = w.compact ? 4 : tokens::kSizeDesktopNavigationHorizontalPadding;
            const float icon_size = w.icon.empty() ? 0.0f : tokens::kSizeDesktopNavigationIconSize;
            const float icon_gap = w.icon.empty() ? 0.0f : tokens::kSizeDesktopNavigationIconGap;
            const float label_width = std::max(1.0f, r.right - r.left - padding * 2 - icon_size - icon_gap);
            const auto label = c.measure(w.text, style, label_width);
            const float visual_height = std::min(r.bottom - r.top, std::max(tokens::kSizeDesktopNavigationVisualHeight, label.height + 8));
            const float inset = (r.bottom - r.top - visual_height) / 2;
            const auto visual = D2D1::RectF(r.left, r.top + inset, r.right, r.bottom - inset);
            if (w.checked) c.fill_round(visual, 8, p.surface);
            else if (hover) c.fill_round(visual, 8, p.surface_pressed);
            const float cy = (r.top + r.bottom) / 2;
            const auto fg = !w.enabled ? p.text_tertiary : w.checked ? p.accent : p.text_secondary;
            if (w.icon.empty()) {
                c.text(w.text, style, D2D1::RectF(r.left + padding, cy - label.height / 2, r.right - padding, cy + label.height / 2), fg, true);
            } else {
                // Centre the icon/label pair as one unit, with the same six-point gap as macOS.
                const float content_width = icon_size + icon_gap + std::min(label_width, label.width);
                const float icon_left = r.left + std::max(padding, (r.right - r.left - content_width) / 2);
                c.icon(w.icon, D2D1::RectF(icon_left, cy - icon_size / 2, icon_left + icon_size, cy + icon_size / 2), fg);
                const float text_left = icon_left + icon_size + icon_gap;
                c.text(w.text, style, D2D1::RectF(text_left, cy - label.height / 2,
                    std::min(r.right - padding, text_left + label_width), cy + label.height / 2), fg);
            }
            break;
        }
        case Kind::button: {
            if (w.compact) {
                const float cy = (r.top + r.bottom) / 2;
                const auto style = TextStyle::callout;
                const float height = c.measure(w.text, style, r.right - r.left - 30).height;
                const float visual_height = std::max(tokens::kSizeDesktopInputVisualHeight, height + 10);
                const auto box = D2D1::RectF(r.left, cy - visual_height / 2, r.right, cy + visual_height / 2);
                c.fill_round(box, w.radius, pressed ? p.surface_pressed : p.surface);
                c.stroke_round(box, w.radius, p.border, 1);
                c.text(w.text, style, D2D1::RectF(r.left + 8, cy - height / 2, r.right - 22, cy + height / 2), w.enabled ? p.text_primary : p.text_tertiary);
                c.icon("chevron-down", D2D1::RectF(r.right - 20, cy - 7, r.right - 6, cy + 7), p.text_secondary);
                break;
            }
            if (info_button(w)) {
                // Keep the full pointer/UIA target while matching the quiet macOS info glyph.
                const auto fg = !w.enabled ? p.text_tertiary : pressed ? p.accent_pressed : hover ? p.accent_hover : p.text_secondary;
                c.icon(w.icon, centered_square(r, tokens::kSizeIconSmall), fg);
                break;
            }
            D2D1_COLOR_F bg{0, 0, 0, 0}, fg = p.text_primary, border{0, 0, 0, 0};
            switch (w.button) {
                case ButtonStyle::primary:
                    bg = pressed ? p.accent_pressed : hover ? p.accent_hover : p.accent;
                    fg = p.on_accent;
                    break;
                case ButtonStyle::secondary:
                    bg = pressed ? p.surface_pressed : hover ? p.surface_muted : p.surface;
                    border = p.border_strong;
                    break;
                case ButtonStyle::plain:
                    bg = pressed ? p.surface_pressed : w.checked ? p.accent_surface :
                        hover ? p.surface_muted : D2D1_COLOR_F{0, 0, 0, 0};
                    fg = w.text.empty() && !w.checked ? p.text_secondary : p.accent;
                    break;
                case ButtonStyle::link:
                    fg = hover ? p.accent_hover : p.accent;
                    break;
                case ButtonStyle::tile:
                    bg = pressed ? p.surface_pressed : hover ? p.surface_muted : p.surface;
                    border = hover ? p.border_strong : p.border;
                    break;
            }
            if (!w.enabled) {
                fg = p.text_tertiary;
                if (w.button == ButtonStyle::primary) bg = p.surface_pressed;
            }
            if (bg.a > 0) c.fill_round(r, w.radius, bg);
            if (border.a > 0) c.stroke_round(r, w.radius, border, 1.0f);
            if (w.button == ButtonStyle::tile) break;
            if (w.text.empty() && !w.icon.empty()) {  // icon-only button (ⓘ): centred glyph
                const float cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
                c.icon(w.icon, D2D1::RectF(cx - 9, cy - 9, cx + 9, cy + 9), fg);
                break;
            }
            const TextStyle style = w.button == ButtonStyle::link ? TextStyle::body : TextStyle::body_strong;
            // Links are left-aligned without the padding used by ordinary buttons.
            // Builder::link reserves only the external-link icon's width.
            const float inner_w = r.right - r.left - (w.button == ButtonStyle::link ? 0.0f : 32.0f) - (w.icon.empty() ? 0 : 26);
            const D2D1_SIZE_F size = c.measure(w.text, style, std::max(10.0f, inner_w));
            const float content_w = size.width + (w.icon.empty() ? 0 : 26);
            float x = w.button == ButtonStyle::link ? r.left : r.left + std::max(16.0f, (r.right - r.left - content_w) / 2);
            const float ty = (r.top + r.bottom) / 2 - size.height / 2;
            if (!w.icon.empty() && w.button != ButtonStyle::link) {
                const float cy = (r.top + r.bottom) / 2;
                c.icon(w.icon, D2D1::RectF(x, cy - 9, x + 18, cy + 9), fg);
                x += 26;
            }
            c.text(w.text, style, D2D1::RectF(x, ty, x + std::max(10.0f, inner_w), ty + size.height), fg, false, w.button == ButtonStyle::link);
            if (!w.icon.empty() && w.button == ButtonStyle::link) {
                const float cy = (r.top + r.bottom) / 2;
                c.icon(w.icon, D2D1::RectF(x + size.width + 6, cy - 8, x + size.width + 22, cy + 8), fg);
            }
            break;
        }
        case Kind::toggle: {
            if (w.compact) {
                const float cy = (r.top + r.bottom) / 2;
                const auto box = D2D1::RectF(r.left + 2, cy - 8, r.left + 18, cy + 8);
                c.fill_round(box, 4, w.checked ? p.selection_fill : p.surface);
                c.stroke_round(box, 4, w.checked ? p.selection_fill : p.border_strong, 1);
                if (w.checked) c.icon("check", D2D1::RectF(r.left + 3, cy - 7, r.left + 17, cy + 7), p.on_selection);
                const float height = c.measure(w.text, w.style, r.right - r.left - 28).height;
                c.text(w.text, w.style, D2D1::RectF(r.left + 28, cy - height / 2, r.right, cy + height / 2), with_alpha(p.text_primary, alpha));
                break;
            }
            if (hover) c.fill_round(r, w.radius, p.surface_muted);
            const float tw = 40, th = 22;
            const float cy = (r.top + r.bottom) / 2;
            const D2D1_RECT_F track = D2D1::RectF(r.right - tw - 8, cy - th / 2, r.right - 8, cy + th / 2);
            c.fill_round(track, th / 2, with_alpha(w.checked ? p.accent : p.border_strong, alpha));
            const float knob_x = w.checked ? track.right - th + 3 : track.left + 3;
            c.fill_round(D2D1::RectF(knob_x, track.top + 3, knob_x + th - 6, track.bottom - 3), (th - 6) / 2,
                         w.checked ? p.on_accent : p.surface);
            const float text_w = r.right - r.left - 64;
            const float lh = c.measure(w.text, w.style, text_w).height;
            const float dh = w.detail.empty() ? 0 : c.measure(w.detail, TextStyle::caption, text_w).height + 2;
            const float top = cy - (lh + dh) / 2;
            c.text(w.text, w.style, D2D1::RectF(r.left + 8, top, r.left + 8 + text_w, top + lh), with_alpha(p.text_primary, alpha));
            if (dh > 0) c.text(w.detail, TextStyle::caption, D2D1::RectF(r.left + 8, top + lh + 2, r.left + 8 + text_w, top + lh + dh), p.text_secondary);
            break;
        }
        case Kind::radio: {
            if (w.compact) {
                const float inset = std::min(8.0f, (r.bottom - r.top - tokens::kSizeDesktopPickerVisualHeight) / 2);
                const auto visual = D2D1::RectF(r.left, r.top + inset + 1, r.right, r.bottom - inset - 1);
                if (w.checked) {
                    c.fill_round(visual, w.radius, p.selection_fill);
                } else if (hover) {
                    c.fill_round(visual, w.radius, p.surface_muted);
                }
                const float th = c.measure(w.text, w.checked ? TextStyle::body_strong : TextStyle::body, std::max(8.0f, r.right - r.left - 8)).height;
                const float cy = (r.top + r.bottom) / 2;
                c.text(w.text, w.checked ? TextStyle::body_strong : TextStyle::body, D2D1::RectF(r.left + 4, cy - th / 2, r.right - 4, cy + th / 2),
                       w.checked ? p.on_selection : p.text_secondary, true);
                break;
            }
            c.fill_round(r, w.radius, w.checked ? p.accent_surface : hover ? p.surface_muted : p.surface);
            c.stroke_round(r, w.radius, w.checked ? p.accent : p.border, w.checked ? 2.0f : 1.0f);
            const float cx = r.left + 24, top = r.top + 12;
            const float title_h = c.line_height(TextStyle::body_strong);
            const float dot_cy = top + title_h / 2;
            c.stroke_round(D2D1::RectF(cx - 9, dot_cy - 9, cx + 9, dot_cy + 9), 9, w.checked ? p.accent : p.border_strong, 1.75f);
            if (w.checked) c.fill_round(D2D1::RectF(cx - 4.5f, dot_cy - 4.5f, cx + 4.5f, dot_cy + 4.5f), 4.5f, p.accent);
            const float text_x = r.left + 44, text_w = r.right - r.left - 56;
            const float h1 = c.measure(w.text, TextStyle::body_strong, text_w).height;
            c.text(w.text, TextStyle::body_strong, D2D1::RectF(text_x, top, text_x + text_w, top + h1), with_alpha(p.text_primary, alpha));
            if (!w.detail.empty())
                c.text(w.detail, TextStyle::caption, D2D1::RectF(text_x, top + h1 + 2, text_x + text_w, r.bottom), p.text_secondary);
            break;
        }
        case Kind::field: {
            const bool focused = s.focused;
            const float inset = std::max(0.0f, (r.bottom - r.top - field_visual_height(c)) / 2);
            const auto visual = D2D1::RectF(r.left, r.top + inset, r.right, r.bottom - inset);
            if (w.compact) {                         // 紧凑界面的输入框：底边深线，聚焦时 2 DIP 强调色。文字仍由原来的编辑控件画
                const float extra = w.group == "passwordWithEye" ? design::size::field_action_space : 0.f;
                c.kit(p).field({r.left, r.top, r.right - r.left + extra, r.bottom - r.top}, L"", L"", focused,
                               w.field_error, w.secret, w.enabled ? design::State::rest : design::State::disabled, w.look.on_color);
                if (scene.paint_fields) {
                    const auto& shown = w.text.empty() ? w.detail : w.text;
                    const float line = c.line_height(TextStyle::body), top = r.top + (r.bottom - r.top - line) / 2;
                    const auto inner = D2D1::RectF(r.left + design::size::field_pad, top, r.right - scene.field_right_inset(w), top + line);
                    c.text_single_line(shown, TextStyle::body, inner, w.text.empty() ? p.text_secondary : p.text_primary);
                }
                break;
            }
            c.fill_round(visual, tokens::kRadiusSmall, p.surface);
            c.stroke_round(visual, tokens::kRadiusSmall, focused ? p.accent : p.border, focused ? 2.0f : 1.0f);
            break;
        }
    }
}

}  // namespace

namespace {
/// 动效偏移后的位置。卡片的底边可以单独走，展开时像长出来
D2D1_RECT_F moved(D2D1_RECT_F r, const Widget& w) {
    if (w.control == CompactControl::pill) return r;
    r.left += w.look.dx;
    r.right += w.look.dx;
    r.top += w.look.dy;
    r.bottom += w.control == CompactControl::card ? w.look.grow : w.look.dy;
    return r;
}
}

void paint(Canvas& canvas, const Palette& base_palette, const Scene& scene, const Interaction& state, float width, float height, float spin, std::optional<D2D1_COLOR_F> background, bool sheet_only) {
    // Resolve feedback through the same top-layer target used by activation.
    const auto target = [&scene](const std::string& id) -> const Widget* {
        const Widget* widget = scene.find(id);
        return widget && widget->enabled && widget->layer == scene.top_layer() ? widget : nullptr;
    };
    const Widget* hovered = target(state.hovered);
    const Widget* pressed = target(state.pressed);
    const Widget* focused = target(state.focused);
    if (focused && !focused->focusable) focused = nullptr;
    const auto tint = background ? *background : scene.backdrop(base_palette, canvas.has_backdrop());
    const auto palette = tint.a < 1 && (tint.a > 0 || canvas.has_backdrop()) ? base_palette.on_glass() : base_palette;
    const bool tool = !scene.menu && !scene.dialog && !scene.flyout && !scene.panel;
    if (!sheet_only) canvas.clear(tint, tool && !palette.high_contrast && tint.a > 0 && tint.a < 1);
    for (int layer = sheet_only ? 1 : 0; layer <= scene.top_layer(); ++layer) {
        const auto& base = scene.layers[static_cast<std::size_t>(layer)];
        if (layer > 0) {
            // 遮罩盖住整个窗口，连选项卡和标题栏一起变暗：它们这时确实点不到
            const bool leading = layer == scene.top_layer();
            canvas.set_zoom(1, {});
            canvas.set_scroll(0);
            auto scrim = palette.high_contrast ? D2D1::ColorF(0, 0, 0, .3f) : palette.role("panelScrim");
            if (leading) scrim.a *= scene.smoke_in;
            canvas.fill_rect(D2D1::RectF(0, 0, width, height), scrim);
            if (leading && scene.dialog_in < 1) {
                canvas.set_zoom(scene.sheet_scale(), scene.sheet_center());
                canvas.set_opacity(scene.sheet_opacity());
                canvas.kit(palette).set_alpha(scene.sheet_opacity());
            }
        }
        const bool split = layer == 0 && scene.right_pane;
        for (int pass = 0; pass < (split ? 3 : 2); ++pass) {
            const bool scrolled = pass > 0;
            const bool right = pass == 2;
            const auto& l = right ? *scene.right_pane : base;
            if (scrolled) {
                canvas.set_scroll(0);
                canvas.push_clip(l.viewport);
                canvas.set_scroll(l.scroll);
            } else {
                canvas.set_scroll(0);
            }
            for (const Widget& w : scene.widgets) {
                if (w.layer != layer || w.scrolls != scrolled || (scrolled && w.right_pane != right)) continue;
                if (scrolled || canvas.partial_frame()) {
                    // Clipping prevents pixels outside the viewport, but does not
                    // avoid DirectWrite layout work. Keep focus strokes and glyph
                    // overhang near the edge, and retain intersecting large panels.
                    auto visible = inflate(moved(scene.visible_rect(w), w), 4.0f);
                    if (w.kind == Kind::signal) visible.bottom = visible.top + 68;
                    if (canvas.outside_damage(visible)) continue;
                    if (scrolled && (visible.right < l.viewport.left || visible.left > l.viewport.right ||
                        visible.bottom < l.viewport.top || visible.top > l.viewport.bottom)) continue;
                }
                const VisualState feedback{&w == hovered, &w == hovered && &w == pressed, &w == focused};
                const auto place = moved(w.rect, w);
                if (w.look.clip_bottom <= place.top) continue;
                const bool faint = w.look.alpha < 1 && !(layer > 0 && scene.dialog_in < 1);
                if (faint) {
                    if (w.look.alpha <= .004f) continue;
                    canvas.set_opacity(w.look.alpha);
                    canvas.kit(palette).set_alpha(w.look.alpha);
                }
                // 延用当前滚动变换和外层裁切。只截取正在展开的下沿，不改变文字排版。
                const bool cropped = w.look.clip_bottom < place.bottom + 4.f;
                if (cropped) canvas.push_clip({0, place.top - 4.f, width, w.look.clip_bottom});
                draw(canvas, palette, w, place, feedback, spin, scene);
                if (faint) {
                    canvas.set_opacity(1);
                    canvas.kit(palette).set_alpha(1);
                }
                if (feedback.focused && w.kind != Kind::field) {
                    if (w.kind == Kind::signal) {
                        // The line spans the client and starts at the viewport edge.
                        const auto ring = D2D1::RectF(w.rect.left + 8, w.rect.top + 3, w.rect.right - 8, w.rect.bottom - 3);
                        canvas.stroke_round(ring, 6, palette.high_contrast ? palette.text_primary : palette.focus_ring,
                                            tokens::kSizeFocusRingWidth);
                    } else if (info_button(w)) {
                        const float size = tokens::kSizeIconSmall + 2 * tokens::kSpaceXs;
                        canvas.stroke_round(centered_square(place, size), size / 2, palette.focus_ring, tokens::kSizeFocusRingWidth);
                    } else if (w.control != CompactControl::none) {
                        // 焦点框贴着看得见的控件，不贴着放大过的点击区域
                        design::Rect ring{place.left, place.top, place.right - place.left, place.bottom - place.top};
                        float radius = design::size::control_radius;
                        if (w.control == CompactControl::switch_state || w.control == CompactControl::switch_left ||
                            w.control == CompactControl::switch_right) {
                            const float x = w.control == CompactControl::switch_left ? ring.x : ring.right() - design::size::toggle_w;
                            ring = {x, ring.y + (ring.h - design::size::toggle_h) / 2, design::size::toggle_w, design::size::toggle_h};
                            radius = design::size::toggle_h / 2;
                        } else if (w.control == CompactControl::row_button) {
                            ring = ring.inset(4);
                        } else if (w.group == "caption") {
                            ring = ring.inset(4);
                        }
                        canvas.kit(palette).focus_ring(ring, radius);
                    } else {
                        canvas.stroke_round(inflate(place, 3), w.radius + 3, palette.focus_ring, tokens::kSizeFocusRingWidth);
                    }
                }
                if (cropped) canvas.pop_clip();
            }
            if (scrolled) {
                canvas.set_scroll(0);
                canvas.pop_clip();
            }
        }
        const auto scrollbar = [&](const Layer& l) {
            const float visible = l.viewport.bottom - l.viewport.top;
            if (scene.resizing || l.content_height <= visible + 1 || visible <= 0) return;
            const float ratio = visible / l.content_height;
            const float bar_h = std::min(visible, std::max(32.0f, visible * ratio));
            const float top = l.viewport.top + (visible - bar_h) * (l.scroll / (l.content_height - visible));
            const float wide = scene.scroll_hot, right = l.viewport.right - 3;
            canvas.kit(palette).fill({right - 3 - 3 * wide, top + 2, 3 + 3 * wide, bar_h - 4}, 1.5f + 1.5f * wide, canvas.kit(palette).colors().text3);
        };
        scrollbar(base);
        if (split) {
            const auto& right = scene.right_pane->viewport;
            const float top = right.top;
            const float bottom = std::min(base.viewport.bottom, right.bottom);
            if (bottom > top)
                canvas.fill_rect({right.left, top, right.left + 1, bottom}, palette.border);
            scrollbar(*scene.right_pane);
        }
        if (layer > 0) {
            canvas.set_zoom(1, {});
            canvas.set_opacity(1);
            canvas.kit(palette).set_alpha(1);
            canvas.set_scroll(0);
        }
    }
}

}  // namespace szu::app
