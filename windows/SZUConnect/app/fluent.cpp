#include "fluent.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include "szu_design.hpp"
#include "views.hpp"

namespace szu::app {
namespace {
namespace size = design::size;

float natural(Builder& b, const std::wstring& text, TextStyle style) {
    return text.empty() ? 0.f : std::ceil(b.measure_text(text, style, 10000).width) + 1;
}
/// 文字行高。小字号下取整到 20 / 17，和设计一致；放大后跟着字体走。
float text_line(Builder& b, TextStyle style, float base) { return std::max(base, b.canvas().line_height(style)); }

float height_of(Builder& b, const std::wstring& text, TextStyle style, float width, float base) {
    return text.empty() ? 0.f : std::max(text_line(b, style, base), b.measure_text(text, style, width).height);
}
}  // namespace

SettingsCard::SettingsCard(Builder& b, std::string id, std::wstring title, float side_width, const Content& side)
    : b_(b), id_(std::move(id)) {
    if (!title.empty()) {
        const auto first = b.scene().widgets.size();
        // 正文来自 DirectWrite，合拢时可能留有不足 1 DIP 的尾数；展开行则已取整。
        // 标题和下面的卡片从同一条整数基线排，避免它们在滑动时改变间距。
        const float start = std::round(b.y());
        Builder head(b.scene(), b.canvas(), b.layer(), b.left() + 1, b.width() - 2 - (side_width > 0 ? side_width + 12 : 0), start);
        head.text(title, TextStyle::body_strong, "textPrimary", Role::heading, id_);
        float bottom = std::max(head.y(), start + text_line(b, TextStyle::body_strong, 20));
        if (side && side_width > 0) {
            Builder end(b.scene(), b.canvas(), b.layer(), b.left() + b.width() - 1 - side_width, side_width, start);
            side(end);
            bottom = std::max(bottom, end.y());
        }
        b.set_y(std::round(bottom) + 7);
        // 分组标题和右侧操作共用一条轨迹，前一组展开时随卡片上沿一起移动。
        end_row(first, "heading." + id_);
    }
    top_ = b.y();
    Widget card;
    card.kind = Kind::panel;
    card.control = CompactControl::card;
    card.anchor = "card." + id_;
    card.rect = D2D1::RectF(b.left(), top_, b.left() + b.width(), top_);
    panel_ = b.scene().widgets.size();
    b.add(std::move(card));
}

void SettingsCard::line(const std::string& anchor) {
    if (!rows_++) return;
    Widget w;
    w.kind = Kind::panel;
    w.control = CompactControl::hairline;
    w.anchor = anchor;
    w.rect = D2D1::RectF(b_.left(), b_.y(), b_.left() + b_.width(), b_.y() + 1);
    b_.add(std::move(w));
}

std::size_t SettingsCard::begin_row(const std::string& anchor) {
    const auto first = b_.scene().widgets.size();
    line(anchor);
    return first;
}

void SettingsCard::end_row(std::size_t first, const std::string& anchor) {
    auto& widgets = b_.scene().widgets;
    for (auto i = first; i < widgets.size(); ++i) widgets[i].anchor = anchor;
}

void SettingsCard::row(const CardRow& given, float width, float height, const Content& content) {
    CardRow spec = given;
    float value = natural(b_, spec.value, TextStyle::caption);
    if (value > 0) {
        const float line = b_.left() + b_.width() - size::row_right - (width > 0 ? width + 10 : 0);
        const float start = b_.left() + (spec.glyph.empty() && !spec.indent && !spec.lead ? size::row_left : size::row_indent);
        if (natural(b_, spec.title, TextStyle::body) + 12 + value > line - start) {      // 放不下就变成第二行说明
            spec.detail = std::exchange(spec.value, {});
            value = 0;
        }
    }
    const float left = b_.left() + (spec.glyph.empty() && !spec.indent && !spec.lead ? size::row_left : size::row_indent);
    const float right = b_.left() + b_.width() - size::row_right;
    const float room = std::max(1.f, right - left - (width > 0 ? width + size::row_right : 0) - (value > 0 ? value + 12 : 0));
    // 独立控件可以换行，整行按钮的箭头始终留在右侧。
    const bool stacked = content && width > 0 && (room < 72 || natural(b_, spec.title, TextStyle::body) > 2 * room);
    const float text = stacked ? right - left : room;
    const float title_h = height_of(b_, spec.title, TextStyle::body, text, 20);
    const float detail_h = height_of(b_, spec.detail, TextStyle::caption, text, 17);
    const float block = title_h + detail_h;
    const float top = b_.y();
    const float least = spec.height > 0 && spec.detail.empty() ? spec.height : spec.detail.empty() ? size::row : size::row_two;
    float h = std::round(std::max({least, block + (spec.height > 0 ? 12 : 22), height + 14}));
    if (stacked) h = std::round(block + 22 + height + 8);
    const float text_top = stacked ? top + 11 : top + (h - block) / 2;
    const auto first = begin_row(spec.id);
    if (!spec.glyph.empty()) {
        Widget glyph;
        glyph.kind = Kind::icon;
        glyph.control = CompactControl::glyph;
        glyph.icon = "f." + spec.glyph;
        glyph.enabled = spec.enabled;
        glyph.tone = spec.title_role == Role::link ? "accent" : "";
        const float cy = stacked ? text_top + title_h / 2 : top + h / 2;
        glyph.rect = D2D1::RectF(b_.left() + size::row_left, cy - 10, b_.left() + size::row_left + 20, cy + 10);
        b_.add(std::move(glyph));
    }
    if (spec.lead) {
        const float box = design::size::check_row, cy = stacked ? text_top + title_h / 2 : top + h / 2;
        Builder lead(b_.scene(), b_.canvas(), b_.layer(), b_.left() + size::row_left, box, cy - box / 2);
        spec.lead(lead);
    }
    const auto add_text = [&](const std::wstring& words, TextStyle style, const std::string& color, Role role, const std::string& id, float y, float hh) {
        Widget w;
        w.kind = Kind::text;
        w.style = style;
        w.text = w.name = words;
        if (!spec.spoken.empty() && id == spec.id) w.name = spec.spoken;
        w.color = color;
        w.role = role;
        w.live = role == Role::status;
        w.id = id;
        w.rect = D2D1::RectF(left, y, left + text, y + hh);
        b_.add(std::move(w));
    };
    add_text(spec.title, TextStyle::body, !spec.enabled ? "textTertiary" : spec.title_role == Role::link ? "accent" : "textPrimary",
             spec.title_role == Role::link ? Role::none : spec.title_role, spec.id, text_top, title_h);
    if (!spec.detail.empty())
        add_text(spec.detail, TextStyle::caption, spec.detail_color, spec.detail_role,
                 spec.detail_id.empty() ? spec.id + ".detail" : spec.detail_id, text_top + title_h, detail_h);
    if (value > 0) {
        const float hh = text_line(b_, TextStyle::caption, 17), x = right - (width > 0 ? width + 10 : 0);
        Widget w;
        w.kind = Kind::text;
        w.style = TextStyle::caption;
        w.color = "textSecondary";
        w.text = spec.value;
        w.rect = D2D1::RectF(x - value, top + (h - hh) / 2, x, top + (h + hh) / 2);
        b_.add(std::move(w));
    }
    if (content && width > 0) {
        const float x = stacked ? left : right - width;
        Builder end(b_.scene(), b_.canvas(), b_.layer(), x, std::min(width, right - x), stacked ? top + 11 + block + 8 : top + (h - height) / 2);
        content(end);
    }
    b_.set_y(top + h);
    end_row(first, spec.id);
}

void SettingsCard::toggle(const CardRow& spec, std::string id, std::wstring name, bool on, std::function<void()> action, bool enabled) {
    const auto state = T(on ? "fluent.on" : "fluent.off");
    const float width = std::max(natural(b_, T("fluent.on"), TextStyle::body), natural(b_, T("fluent.off"), TextStyle::body)) + 10 + size::toggle_w;
    const float height = std::max(size::control_height, std::ceil(b_.canvas().line_height(TextStyle::body)) + 8);
    row(spec, width, height, [&](Builder& end) {
        Widget w;
        w.kind = Kind::toggle;
        w.control = CompactControl::switch_state;
        w.role = Role::toggle;
        w.id = std::move(id);
        w.name = std::move(name);
        w.text = state;
        w.style = TextStyle::body;
        w.checked = on;
        w.enabled = enabled;
        w.focusable = true;
        w.radius = size::control_radius;
        w.action = std::move(action);
        w.rect = D2D1::RectF(end.left(), end.y(), end.left() + end.width(), end.y() + height);
        end.add(std::move(w));
        end.gap(height);
    });
}

void SettingsCard::button(const CardRow& spec, std::string id, std::wstring name, std::function<void()> action,
                          std::string end, bool enabled, bool expanded) {
    auto& widgets = b_.scene().widgets;
    const auto at = widgets.size() + (rows_ ? 1 : 0);   // 细线之后、图标和文字之前
    const float top = b_.y();
    CardRow text = spec;
    text.enabled = enabled;
    row(text, end.empty() ? 0.f : 12.f);
    Widget w;
    w.kind = Kind::button;
    w.control = CompactControl::row_button;
    w.role = Role::button;
    w.button = ButtonStyle::plain;
    w.id = std::move(id);
    w.name = std::move(name);
    w.tone = std::move(end);
    w.checked = expanded;
    w.enabled = enabled;
    w.focusable = true;
    w.radius = size::card_radius;
    w.action = std::move(action);
    w.anchor = spec.id;
    w.rect = D2D1::RectF(b_.left(), top, b_.left() + b_.width(), b_.y());
    b_.add(std::move(w));                               // 先补齐层号等公共字段，再挪到文字下面
    std::rotate(widgets.begin() + static_cast<std::ptrdiff_t>(at), widgets.end() - 1, widgets.end());
    buttons_.push_back(at);
}

void SettingsCard::body(const std::string& anchor, float left, float top, float bottom, const Content& content, bool separate) {
    const auto first = separate ? begin_row(anchor) : b_.scene().widgets.size();
    Builder inner(b_.scene(), b_.canvas(), b_.layer(), b_.left() + left, b_.width() - left - size::row_right, b_.y() + top);
    content(inner);
    b_.set_y(std::round(inner.y() + bottom));
    end_row(first, anchor);
}

void SettingsCard::finish() {
    if (std::exchange(done_, true)) return;
    auto& widgets = b_.scene().widgets;
    if (!rows_) {
        widgets[panel_].control = CompactControl::none;
        widgets[panel_].fill.clear();
        return;
    }
    widgets[panel_].rect.bottom = b_.y();
    for (const auto i : buttons_) {
        widgets[i].first = widgets[i].rect.top <= top_ + .5f;
        widgets[i].last = widgets[i].rect.bottom >= b_.y() - .5f;
    }
}

void card_gap(Builder& b) { b.gap(size::group_gap); }

float card_button_width(Builder& b, const std::wstring& label, bool tail) { return natural(b, label, TextStyle::body) + 2 * size::button_pad + (tail ? 18 : 0); }

float card_combo_width(Builder& b, const std::wstring& label) { return std::max(104.f, natural(b, label, TextStyle::body) + size::combo_padding); }

namespace {
constexpr float kCapHeight = 22, kCapPad = 7, kCapGap = 4;
std::vector<std::wstring> split(const std::wstring& text, std::wstring_view mark) {
    std::vector<std::wstring> out;
    std::size_t from = 0;
    for (auto at = text.find(mark); at != std::wstring::npos; at = text.find(mark, from)) {
        out.push_back(text.substr(from, at - from));
        from = at + mark.size();
    }
    out.push_back(text.substr(from));
    return out;
}
float cap_width(Builder& b, const std::wstring& key) { return std::max(24.f, natural(b, key, TextStyle::caption) + 2 * kCapPad); }
template <class Each> float each_cap(Builder& b, const std::wstring& keys, Each each) {
    float x = 0;
    bool first = true;
    for (const auto& group : split(keys, L" / ")) {
        if (!std::exchange(first, false)) x += 8;                        // 两组之间空开一点，不用再写“或”
        for (const auto& key : split(group, L"+")) {
            const float w = cap_width(b, key);
            each(x, w, key);
            x += w + kCapGap;
        }
    }
    return x > 0 ? x - kCapGap : 0;
}
}  // namespace

float card_keys_width(Builder& b, const std::wstring& keys) { return each_cap(b, keys, [](float, float, const std::wstring&) {}); }

void card_keys(Builder& b, const std::wstring& keys) {
    const float height = std::max(kCapHeight, std::round(b.canvas().line_height(TextStyle::caption)) + 5);
    each_cap(b, keys, [&](float x, float w, const std::wstring& key) {
        Widget cap;
        cap.kind = Kind::panel;
        cap.control = CompactControl::key_cap;
        cap.text = key;
        cap.rect = D2D1::RectF(b.left() + x, b.y(), b.left() + x + w, b.y() + height);
        b.add(std::move(cap));
    });
    b.gap(height);
}

void card_buttons(Builder& b, std::vector<ButtonSpec> items) {
    const float height = std::max(size::control_height, std::round(b.canvas().line_height(TextStyle::body)) + 12);
    float x = b.left() + b.width();
    for (auto it = items.rbegin(); it != items.rend(); ++it) {
        const bool tail = it->icon == "external-link";
        const float width = it->label.empty() ? size::icon_button : card_button_width(b, it->label, tail);
        Widget w;
        w.kind = Kind::button;
        w.control = CompactControl::button;
        w.role = Role::button;
        w.style = TextStyle::body;
        w.id = std::move(it->id);
        w.text = it->label;
        w.name = it->label;
        w.button = it->style;
        w.icon = std::move(it->icon);
        w.action = std::move(it->action);
        w.enabled = it->enabled;
        w.focusable = true;
        w.radius = size::control_radius;
        w.rect = D2D1::RectF(std::max(b.left(), x - width), b.y(), x, b.y() + height);
        x -= width + 8;
        b.add(std::move(w));
    }
    // 从右往左排的，读屏和 Tab 仍要从左往右
    auto& widgets = b.scene().widgets;
    std::reverse(widgets.end() - static_cast<std::ptrdiff_t>(items.size()), widgets.end());
    b.gap(height);
}

void card_field(Builder& b, const std::wstring& label, float label_width, const std::function<void(Builder&)>& field) {
    const float h = std::max(size::control_height, std::round(b.canvas().line_height(TextStyle::body)) + 12);
    const float text = b.canvas().line_height(TextStyle::caption);
    Widget w;
    w.kind = Kind::text;
    w.style = TextStyle::caption;
    w.color = "textSecondary";
    w.text = label;
    w.rect = D2D1::RectF(b.left(), b.y() + (h - text) / 2, b.left() + label_width, b.y() + (h + text) / 2);
    b.add(std::move(w));
    Builder input(b.scene(), b.canvas(), b.layer(), b.left() + label_width + 12, b.width() - label_width - 12, b.y());
    field(input);
    b.set_y(std::max(b.y() + h, input.y()));
}

}  // namespace szu::app
