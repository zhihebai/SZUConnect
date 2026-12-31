#include "compact_controls.hpp"

#include <algorithm>
#include <cmath>

#include "szu_kit.hpp"

namespace szu::app {
namespace ui = szu::design;
namespace {

ui::Text text_of(TextStyle s) {
    switch (s) {
        case TextStyle::hero: case TextStyle::title: case TextStyle::panel_title: return ui::kTitle;
        case TextStyle::headline: return ui::kAsk;
        case TextStyle::body_strong: case TextStyle::callout_strong: return ui::kBodyStrong;
        case TextStyle::caption: return ui::kCaption;
        case TextStyle::caption_strong: return ui::kCaptionStrong;
        case TextStyle::mono: return ui::kMono;
        default: return ui::kBody;
    }
}
// 未映射的图标由 Canvas::icon 绘制。
std::string_view glyph_of(std::string_view n) {
    static constexpr std::pair<std::string_view, std::string_view> map[]{{"more", "more"}, {"refresh", "redo"}, {"loader", "redo"}, {"stop", "stop"}, {"chevron-down", "down"}, {"chevron-right", "right"}, {"chevron-up", "up"}, {"arrow-left", "left"}, {"close", "x"}, {"x", "x"}, {"check", "check"},
        {"search", "search"}, {"share", "share"}, {"export", "share"}, {"download", "dl"}, {"eye", "eye"}, {"eye-off", "eyeoff"}, {"eye-hidden", "eyeoff"}, {"plus", "plus"}, {"minus", "minus"}, {"copy", "copy"}, {"key", "key"}, {"activity", "wave"}, {"pulse", "wave"}, {"settings", "gear"}, {"sliders", "gear"}, {"external-link", "out"}, {"info", "info"}, {"bell", "bell"}, {"wifi", "wifi"}};
    for (const auto& [from, to] : map) if (n == from) return to;
    return {};
}
ui::Rect rect_of(const D2D1_RECT_F& r) { return {r.left, r.top, r.right - r.left, r.bottom - r.top}; }
}  // namespace

bool draw_home_control(Canvas& c, const Palette& p, const Widget& w, const D2D1_RECT_F& bounds, bool hover, bool pressed, float spin) {
    if (w.control == CompactControl::none) return false;
    ui::Kit& k = c.kit(p); const ui::Colors& q = k.colors(); const ui::Rect r = rect_of(bounds); const float cy = r.y + r.h / 2;
    // 首帧或离屏绘制缺少动画采样时，直接使用控件状态。
    const bool still = !w.look.sampled && w.look.on < 0 && w.look.hover == 0 && w.look.press == 0;
    const ui::Feel s = !w.enabled ? ui::Feel(ui::State::disabled) :
        still ? ui::Feel(hover ? 1.f : 0.f, pressed ? 1.f : 0.f) : ui::Feel(w.look.hover, w.look.press);
    const double on = w.look.on < 0 ? double(w.checked) : w.look.on;
    const auto draw_switch = [&](float x) {
        k.toggle(x, cy - ui::size::toggle_h / 2, w.look.knob_on < 0 ? on : w.look.knob_on,
                 s, w.look.on_color, w.look.knob_hover, w.look.knob_press);
    };
    const std::uint32_t ink = w.enabled ? q.text : q.text3; const ui::Text t = text_of(w.style);
    const auto label = [&](float x, float right) { if (!w.text.empty() && right > x) k.text(w.text, t, {x, r.y, right - x, r.h}, ink); };
    if (w.kind == Kind::panel && w.control == CompactControl::button) {
        k.row_back(r, 0, s);
        return true;
    }
    switch (w.control) {
        case CompactControl::card:
            if (w.tone == "helpAnswer" || w.tone == "rulePreview") {
                // These are translucent fills inside an existing card. Keep its border and high-contrast colors intact.
                if (!p.high_contrast && r.w > 2 && r.h > 2) {
                    if (w.tone == "helpAnswer") k.fill({r.x + 1, r.y, r.w - 2, r.h - 1}, 0, q.fill_press);
                    else k.fill(r.inset(1), ui::size::card_radius - 1, (q.ok & 0xFFFFFF00u) | 0x14u);
                }
            } else k.card(r);
            return true;
        case CompactControl::hairline:
            // 卡片左右已有一层描边，分隔线只接到内沿。
            if (r.w > 2) k.rule(r.x + 1, r.right() - 1, r.y, q.card_edge);
            return true;
        case CompactControl::glyph:
            if (w.tone == "stationChevron" || w.tone == "disclosureChevron")
                k.icon("right", r, w.tone == "stationChevron" ? q.text3 : q.text2, r.w, 1.4f, static_cast<float>(90 * on));
            else k.icon(w.icon, r, w.tone == "accent" ? q.accent_text : w.tone == "warning" ? q.warn_text : ink, ui::size::row_icon);
            return true;
        case CompactControl::foot: k.fill(r, 0, q.foot); k.rule(r.x, r.right(), r.y, q.card_edge); return true;
        case CompactControl::notice: if (w.tone == "warning") { k.fill(r, ui::size::card_radius, q.notice); k.border(r, ui::size::card_radius, q.card_edge); } else k.card(r); return true;
        case CompactControl::step: k.step(r.x, r.y, w.text.empty() ? 0 : _wtoi(w.text.c_str())); return true;
        case CompactControl::key_cap: k.key_cap(r, w.text); return true;
        case CompactControl::progress: k.busy_bar(r, spin / 360.0 * 0.9); return true;
        case CompactControl::dialog: {
            constexpr float corner = ui::size::panel_radius;
            if (!p.high_contrast) {
                for (int i = 7; i > 0; --i) {
                    auto ring = r.inset(-static_cast<float>(i));
                    ring.y += .35f * i;
                    const auto depth = static_cast<unsigned>((8 - i) * (8 - i));
                    k.border(ring, corner + i, 0x05132200u | (depth * (p.dark ? 29 : 19) / 49));
                }
            }
            k.fill(r, corner, q.dialog);
            k.border(r, corner, q.flyout_edge);
            return true;
        }
        case CompactControl::dialog_foot: k.sheet_foot(r, w.radius); return true;
        case CompactControl::menu_line: k.rule(r.x, r.right(), r.y, q.hair); return true;
        case CompactControl::menu_item:
            if (w.role == Role::text) { k.text(w.text, ui::kCaption, {r.x + ui::size::menu_text_pad, r.y, r.w - 2 * ui::size::menu_text_pad, r.h}, q.text2); return true; }
            if (w.group == "combo") {
                k.row_back(r, w.checked ? 1 : 0, s);
                k.text(w.text, ui::kBody, {r.x + 11, r.y, r.w - 22, r.h}, ink);
                return true;
            }
            k.menu_item(r, w.text, w.detail, w.compact, w.checked, s, w.icon);
            return true;
        case CompactControl::pill: k.pill(r.x + w.look.dx, r.y, r.w + w.look.grow); return true;
        case CompactControl::row_button: {
            k.card_row(r, s, w.first, w.last);
            if (w.tone.empty()) return true;
            const ui::Rect end{r.right() - ui::size::row_right - 12, r.y, 12, r.h};
            const bool turn = w.tone == "down"; k.icon(w.tone, {end.x + (turn ? 0 : 2 * s.hover), end.y, end.w, end.h}, w.enabled ? q.text2 : q.text3, 12, 1.4f, turn ? static_cast<float>(180 * on) : 0);
            return true;
        }
        case CompactControl::switch_state: {
            const float x = r.right() - ui::size::toggle_w; draw_switch(x);
            if (!w.text.empty()) k.text(w.text, ui::kBody, {r.x, r.y, x - 10 - r.x, r.h}, ink, ui::Align::right);
            return true;
        }
        case CompactControl::link: k.link(r, w.text, s, w.center ? ui::Align::center : w.compact ? ui::Align::left : ui::Align::right, t); return true;
        case CompactControl::switch_left: draw_switch(r.x); label(r.x + ui::size::toggle_w + ui::size::toggle_label_gap, r.right()); return true;
        case CompactControl::switch_right: draw_switch(r.right() - ui::size::toggle_w); label(r.x, r.right() - ui::size::toggle_w - ui::size::toggle_label_gap); return true;
        case CompactControl::checkbox:
            if (w.style == TextStyle::caption) {
                k.check(r.x, cy - 8, on, s, 16, w.look.on_color);
                label(r.x + 24, r.right());
                return true;
            }
            k.check(r.x, cy - ui::size::check / 2, on, s, ui::size::check, w.look.on_color);
            label(r.x + ui::size::check + ui::size::check_label_gap, r.right()); return true;
        case CompactControl::radio: k.radio(r.x, cy - ui::size::check / 2, on, s); label(r.x + ui::size::check + ui::size::check_label_gap, r.right()); return true;
        case CompactControl::list_row: k.row_back(r, on, s); return true;
        case CompactControl::combo: k.combo(r, w.text, s); return true;
        case CompactControl::tab: k.tab(r, glyph_of(w.icon), w.text, on, s, w.checked, false); return true;
        default: break;
    }
    const std::string_view g = glyph_of(w.icon); const bool icon = !w.icon.empty();
    const float turn = w.look.turn != 0 ? w.look.turn : w.kind == Kind::spinner ? spin : 0;
    if (w.button == ButtonStyle::primary || w.button == ButtonStyle::secondary) {
        k.button(r, w.text, w.button == ButtonStyle::primary ? ui::Fill::accent : ui::Fill::standard, s, w.icon == "external-link" ? std::string_view{"out"} : std::string_view{});
        return true;
    }
    if (w.id.starts_with("home.station.")) {
        const auto emphasis = w.look.on < 0 ? float(w.color == "textPrimary") : static_cast<float>(w.look.on);
        const auto color = !w.enabled ? q.text3 : ui::blend(q.text2, q.text, std::max(emphasis, s.hover));
        k.text(w.text, t, r, color, ui::Align::center);
        if (s.hover > 0) {
            const auto width = std::min(r.w, k.measure(w.text, t).w);
            const auto left = r.x + (r.w - width) / 2;
            k.rule(left, left + width, std::floor(r.bottom() - 1),
                   p.high_contrast ? q.text : ui::blend(q.text3 & 0xFFFFFF00u, q.text3, s.hover));
        }
        return true;
    }
    // The footer time and its glyph share the same foreground, including during a refresh.
    const bool time_button = w.id == "home.cancel" ||
        (w.id == "home.refresh" && (!w.text.empty() || r.w > ui::size::icon_button));
    const auto secondary = !w.enabled ? q.text3 : time_button && s.hover > 0 ? ui::blend(q.text2, q.text, s.hover) : q.text2;
    if (w.text.empty()) {
        if (w.group == "caption") {
            const bool close = w.id.ends_with(".close");
            const float hot = std::max(s.hover, s.press);
            auto foreground = ink;
            if (hot > 0) {
                if (p.high_contrast) {
                    k.fill(r, 0, q.accent);
                    foreground = q.on_accent;
                } else {
                    const auto back = close ? ui::blend(0xC42B1CFFu, 0xB3271CFFu, s.press / hot) :
                                              ui::blend(q.fill, q.fill_press, s.press / hot);
                    k.fill(r, 0, ui::blend(back & 0xFFFFFF00u, back, hot));
                    if (close && hot > .5f) foreground = 0xFFFFFFFFu;
                }
            }
            const int kind = close ? 3 : w.id == "compact.minimize" ? 0 : w.icon == "window-restore" ? 2 : 1;
            k.caption_glyph(kind, r.x + r.w / 2, cy, foreground);
            return true;
        }
        if (time_button) {
            if (s.hover > 0 || s.press > 0) k.icon_button(r, "", s);
            k.icon(g, r, secondary, 14, 1.15f, turn);
            return true;
        }
        if (w.id == "account.show" && !p.high_contrast) {
            // 内缩方形悬停背景以避开输入框焦点线，点击范围保持不变。
            const float side = std::min({ui::size::field_action, r.w, r.h}) - 2;
            if (side > 0) k.icon_button({r.x + (r.w - side) / 2, cy - side / 2, side, side}, g, s);
            return true;
        }
        if (g.empty()) { if (s.hover > 0 || s.press > 0) k.icon_button(r, "", s); c.icon(w.icon, D2D1::RectF(r.x + r.w / 2 - 8, cy - 8, r.x + r.w / 2 + 8, cy + 8), w.enabled ? p.text_primary : p.text_tertiary); }
        else k.icon_button(r, g, s, 0, ui::size::icon, turn);
        return true;
    }
    if (s.hover > 0 || s.press > 0) k.icon_button(r, "", s);
    const bool chevron = g == "down" || g == "right"; const float z = !icon ? 0 : chevron ? 8.f : 14.f, gap = icon ? 8.f : 0;
    if (r.w <= z + gap) {
        if (icon && !g.empty() && r.w > 0) k.icon(g, r, secondary, std::min(z, r.w), chevron ? 1.8f : 1.15f, turn);
        return true;
    }
    const float tw = std::min(k.measure(w.text, t).w, r.w - z - gap), x = r.x + (r.w - tw - z - gap) / 2;
    const auto label_ink = !w.enabled ? q.text3 : w.button == ButtonStyle::link ? q.accent_text :
                           w.color == "panelInk" || w.color == "textPrimary" ? q.text : secondary;
    k.text(w.text, t, {x, r.y, tw + 1, r.h}, label_ink);
    if (icon && !g.empty()) k.icon(g, {x + tw + gap, r.y, z, r.h}, secondary, z, chevron ? 1.8f : 1.15f, turn);
    return true;
}

}  // namespace szu::app
