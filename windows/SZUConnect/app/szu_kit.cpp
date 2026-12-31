#include "szu_kit.hpp"

#include <dwrite_2.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace szu::design {
namespace {

template <class T> void drop(T*& p) { if (p) { p->Release(); p = nullptr; } }
D2D1_COLOR_F color(std::uint32_t v, float a) { return D2D1::ColorF(((v >> 24) & 255) / 255.f, ((v >> 16) & 255) / 255.f, ((v >> 8) & 255) / 255.f, (v & 255) / 255.f * a); }
D2D1_RECT_F rc(Rect r) { return D2D1::RectF(r.x, r.y, r.x + r.w, r.y + r.h); }
D2D1_POINT_2F pt(double x, double y) { return D2D1::Point2F(static_cast<float>(x), static_cast<float>(y)); }

struct IconPath { const char *name, *stroke, *fill; };
constexpr IconPath kIcons[]{
#include "szu_icons.inc"
};

/// 圆弧换算成贝塞尔，每段不超过 90 度。图标里没有旋转的椭圆，所以不处理旋转角。
void arc(ID2D1GeometrySink* sink, double x0, double y0, double rx, double ry, bool large, bool sweep, double x1, double y1) {
    const double dx = (x0 - x1) / 2, dy = (y0 - y1) / 2; double q = dx * dx / (rx * rx) + dy * dy / (ry * ry);
    if (q > 1) { rx *= std::sqrt(q); ry *= std::sqrt(q); q = 1; }
    const double f = (large == sweep ? -1 : 1) * std::sqrt(std::max(0.0, (1 - q) / std::max(q, 1e-9))), cx = f * rx * dy / ry + (x0 + x1) / 2, cy = -f * ry * dx / rx + (y0 + y1) / 2;
    const double a0 = std::atan2((y0 - cy) / ry, (x0 - cx) / rx); double da = std::atan2((y1 - cy) / ry, (x1 - cx) / rx) - a0;
    if (sweep && da <= 0) da += 2 * kPi; else if (!sweep && da >= 0) da -= 2 * kPi;
    const int n = std::max(1, static_cast<int>(std::ceil(std::abs(da) / (kPi / 2) - 1e-6))); const double s = da / n, k = 4.0 / 3 * std::tan(s / 4);
    for (int i = 0; i < n; ++i) { const double a = a0 + s * i, b = a + s; sink->AddBezier(D2D1::BezierSegment(pt(cx + rx * (std::cos(a) - k * std::sin(a)), cy + ry * (std::sin(a) + k * std::cos(a))), pt(cx + rx * (std::cos(b) + k * std::sin(b)), cy + ry * (std::sin(b) - k * std::cos(b))), pt(cx + rx * std::cos(b), cy + ry * std::sin(b)))); }
}

/// 支持 SVG 路径命令 M L H V C S Q A Z 及对应的小写形式。
void build(ID2D1GeometrySink* sink, const char* s, bool filled) {
    float x = 0, y = 0, sx = 0, sy = 0, cx = 0, cy = 0; char cmd = 0, last = 0; bool open = false;
    const auto skip = [&] { while (*s == ' ' || *s == ',' || *s == '\n') ++s; };
    const auto num = [&] { skip(); const char* p = s; if (*p == '-' || *p == '+') ++p; bool dot = false; while ((*p >= '0' && *p <= '9') || (*p == '.' && !dot)) { if (*p == '.') dot = true; ++p; } const std::string t(s, p); s = p; return static_cast<float>(std::atof(t.c_str())); };
    const auto flag = [&] { skip(); return *s++ == '1'; };
    // 闭合时对齐起点，消除相对坐标累积误差产生的短线。
    const auto snap = [&] { if (std::abs(x - sx) < 1e-3f && std::abs(y - sy) < 1e-3f) { x = sx; y = sy; } };
    const auto close = [&](bool z) { if (open) sink->EndFigure(z ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN); open = false; };
    for (skip(); *s; skip()) {
        if (std::isalpha(static_cast<unsigned char>(*s))) cmd = *s++;
        const bool rel = cmd >= 'a'; const float bx = rel ? x : 0, by = rel ? y : 0;
        switch (cmd & ~0x20) {
            case 'M': close(false); x = bx + num(); y = by + num(); sx = x; sy = y; sink->BeginFigure(pt(x, y), filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW); open = true; cmd = rel ? 'l' : 'L'; break;
            case 'L': x = bx + num(); y = by + num(); snap(); sink->AddLine(pt(x, y)); break;
            case 'H': x = bx + num(); sink->AddLine(pt(x, y)); break;
            case 'V': y = by + num(); sink->AddLine(pt(x, y)); break;
            case 'C': case 'S': {
                float a, b; if ((cmd & ~0x20) == 'S') { const bool smooth = last == 'C' || last == 'S'; a = smooth ? 2 * x - cx : x; b = smooth ? 2 * y - cy : y; } else { a = bx + num(); b = by + num(); }
                cx = bx + num(); cy = by + num(); x = bx + num(); y = by + num(); sink->AddBezier(D2D1::BezierSegment(pt(a, b), pt(cx, cy), pt(x, y))); break; }
            case 'Q': cx = bx + num(); cy = by + num(); x = bx + num(); y = by + num(); sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(pt(cx, cy), pt(x, y))); break;
            case 'A': { const float rx = num(), ry = num(); num(); const bool large = flag(), sweep = flag(); const float ox = x, oy = y; x = bx + num(); y = by + num(); snap(); arc(sink, ox, oy, rx, ry, large, sweep, x, y); break; }
            case 'Z': close(true); x = sx; y = sy; break;
            default: ++s; break;
        }
        last = static_cast<char>(cmd & ~0x20);
    }
    close(false);
}
ID2D1PathGeometry* parse(ID2D1Factory* f, const char* d, bool filled) {
    if (!d || !*d) return nullptr;
    ID2D1PathGeometry* g = nullptr; ID2D1GeometrySink* sink = nullptr;
    if (FAILED(f->CreatePathGeometry(&g))) return nullptr;
    if (SUCCEEDED(g->Open(&sink))) { build(sink, d, filled); sink->Close(); sink->Release(); }
    return g;
}
}  // namespace

std::uint32_t blend(std::uint32_t a, std::uint32_t b, double t) {
    std::uint32_t o = 0;
    for (int s = 24; s >= 0; s -= 8) { const double x = (a >> s) & 255, y = (b >> s) & 255; o |= static_cast<std::uint32_t>(std::lround(x + (y - x) * clamp01(t))) << s; }
    return o;
}

Colors system_colors() {
    const auto sys = [](int i) { const COLORREF v = GetSysColor(i); return (static_cast<std::uint32_t>(GetRValue(v)) << 24) | (static_cast<std::uint32_t>(GetGValue(v)) << 16) | (static_cast<std::uint32_t>(GetBValue(v)) << 8) | 0xFFu; };
    const std::uint32_t text = sys(COLOR_WINDOWTEXT), back = sys(COLOR_WINDOW), face = sys(COLOR_BTNFACE), mark = sys(COLOR_HIGHLIGHT), on = sys(COLOR_HIGHLIGHTTEXT), gray = sys(COLOR_GRAYTEXT), hot = sys(COLOR_HOTLIGHT);
    Colors c = kLight;
    c.text = c.text2 = text; c.text3 = gray; c.hair = c.flyout_edge = c.ring = c.field_edge = c.field_edge_bottom = text;
    c.button_edge = c.button_edge_hover = sys(COLOR_BTNTEXT);
    c.bar = c.card = c.foot = c.notice = c.menu = back; c.card_edge = text;
    c.flyout = c.window = c.dialog = c.field = c.field_focus = c.box = back;
    c.button = c.button_hover = c.button_press = face; c.fill = c.fill_press = mark & 0xFFFFFF40;
    c.ok = c.warn = c.bad = c.ok_text = c.warn_text = c.bad_text = text; c.accent = c.accent_hover = c.accent_press = mark; c.on_accent = on; c.accent_text = hot; c.accent_off = gray; c.on_accent_off = back; c.accent_edge = mark; c.focus = text; c.focus_inner = back;
    return c;
}
Colors with_accent(Colors b, std::uint32_t a) { b.accent = a; b.accent_hover = blend(b.window, a, .9); b.accent_press = blend(b.window, a, .8); return b; }

Kit::Kit(ID2D1RenderTarget* target, IDWriteFactory* write, const Colors& colors, bool dark, Fonts fonts, float text_scale) : rt_(target), dw_(write), c_(colors), dark_(dark), f_(std::move(fonts)), ts_(text_scale) {
    rt_->GetFactory(&d2_);
    rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), &b_);
    const auto cap = D2D1_CAP_STYLE_ROUND;
    d2_->CreateStrokeStyle(D2D1::StrokeStyleProperties(cap, cap, cap, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round_);
    const float dash[]{0.f, 6 / 1.8f};                                             // 圆头 + 零长实线 = 圆点，间隔 6 DIP
    d2_->CreateStrokeStyle(D2D1::StrokeStyleProperties(cap, cap, cap, D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_CUSTOM), dash, 2, &dots_);
}
void Kit::prepare_text() {
    if (text_ready_) return;
    text_ready_ = true;
    // 数字等宽：毫秒数、时间上下对齐，跳动时也不左右晃
    if (SUCCEEDED(dw_->CreateTypography(&digits_))) digits_->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1});
    // 字体回退：西文字体没有的字（汉字、全角标点）交给微软雅黑 UI。系统不支持时退回系统默认回退。
    IDWriteFactory2* f2 = nullptr;
    if (SUCCEEDED(dw_->QueryInterface(__uuidof(IDWriteFactory2), reinterpret_cast<void**>(&f2)))) {
        IDWriteFontFallbackBuilder* b = nullptr; IDWriteFontFallback *all = nullptr, *sys = nullptr;
        if (SUCCEEDED(f2->CreateFontFallbackBuilder(&b))) {
            const DWRITE_UNICODE_RANGE r[]{{0x2E80, 0x9FFF}, {0xF900, 0xFAFF}, {0xFE30, 0xFE4F}, {0xFF00, 0xFFEF}};
            const WCHAR* names[]{f_.cjk.c_str()};
            b->AddMapping(r, 4, names, 1, nullptr, L"zh-CN", nullptr, 1.f);
            if (SUCCEEDED(f2->GetSystemFontFallback(&sys))) { b->AddMappings(sys); sys->Release(); }
            const DWRITE_UNICODE_RANGE rest[]{{0x0, 0x10FFFF}}; const WCHAR* last[]{f_.latin.c_str(), f_.cjk.c_str()};
            b->AddMapping(rest, 1, last, 2, nullptr, L"zh-CN", nullptr, 1.f);        // 兜底：任何字符都有字体可用
            if (SUCCEEDED(b->CreateFontFallback(&all))) fallback_ = all;
            b->Release();
        }
        f2->Release();
    }
}
Kit::~Kit() {
    for (auto& entry : inset_paths_) drop(entry.second);
    for (auto& [k, v] : formats_) drop(v);
    for (auto& [k, g] : glyphs_) { drop(g.stroke); drop(g.fill); }
    drop(fallback_); drop(digits_); drop(dots_); drop(round_); drop(b_); drop(d2_);
}

ID2D1SolidColorBrush* Kit::brush(std::uint32_t v, float a) { a *= alpha_; b_->SetColor(color(v, a)); return b_; }
void Kit::fill(Rect r, float radius, std::uint32_t v) { if (radius > 0) rt_->FillRoundedRectangle(D2D1::RoundedRect(rc(r), radius, radius), brush(v)); else rt_->FillRectangle(rc(r), brush(v)); }
void Kit::border(Rect r, float radius, std::uint32_t v, float w) { const float q = std::max(0.f, radius - w / 2); rt_->DrawRoundedRectangle(D2D1::RoundedRect(rc(r.inset(w / 2)), q, q), brush(v), w); }
void Kit::rule(float x1, float x2, float y, std::uint32_t v) { rt_->FillRectangle(D2D1::RectF(x1, y, x2, y + 1), brush(v)); }
void Kit::vrule(float x, float y1, float y2, std::uint32_t v) { rt_->FillRectangle(D2D1::RectF(x, y1, x + 1, y2), brush(v)); }

IDWriteTextFormat* Kit::format(const Text& t) {
    prepare_text();
    const std::string key = std::to_string(t.size) + '/' + std::to_string(t.weight) + (t.mono ? "m" : "") + '/' + std::to_string(t.line);
    IDWriteTextFormat*& f = formats_[key];
    if (!f) {
        const float size = t.size * ts_, line = t.line * ts_;
        dw_->CreateTextFormat((t.mono ? f_.mono : f_.latin).c_str(), nullptr, static_cast<DWRITE_FONT_WEIGHT>(t.weight), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &f);
        if (f) f->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, line, std::round(line / 2 + size * 0.38f));   // 基线让汉字在行内居中
    }
    return f;
}
void Kit::text(std::wstring_view s, const Text& t, Rect box, std::uint32_t v, Align a, bool wrap) {
    IDWriteTextFormat* f = format(t); if (!f || s.empty()) return;
    IDWriteTextLayout* l = nullptr; if (FAILED(dw_->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), f, std::max(1.f, box.w), std::max(1.f, box.h), &l))) return;
    if (digits_) l->SetTypography(digits_, {0, static_cast<UINT32>(s.size())});
    if (fallback_) { IDWriteTextLayout2* l2 = nullptr; if (SUCCEEDED(l->QueryInterface(__uuidof(IDWriteTextLayout2), reinterpret_cast<void**>(&l2)))) { l2->SetFontFallback(static_cast<IDWriteFontFallback*>(fallback_)); l2->Release(); } }
    l->SetTextAlignment(a == Align::center ? DWRITE_TEXT_ALIGNMENT_CENTER : a == Align::right ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    if (!wrap) { l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP); IDWriteInlineObject* dots = nullptr; if (SUCCEEDED(dw_->CreateEllipsisTrimmingSign(f, &dots))) { const DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0}; l->SetTrimming(&trim, dots); dots->Release(); } }
    const float h = t.line * ts_, y = wrap ? box.y : box.y + (box.h - h) / 2;
    rt_->DrawTextLayout(pt(box.x, y), l, brush(v), D2D1_DRAW_TEXT_OPTIONS_NONE); l->Release();
}
Size Kit::measure(std::wstring_view s, const Text& t, float max_width) {
    IDWriteTextLayout* l = nullptr; Size o; if (!format(t) || FAILED(dw_->CreateTextLayout(s.data(), static_cast<UINT32>(s.size()), format(t), max_width, 10000, &l))) return o;
    if (digits_) l->SetTypography(digits_, {0, static_cast<UINT32>(s.size())});
    if (fallback_) { IDWriteTextLayout2* l2 = nullptr; if (SUCCEEDED(l->QueryInterface(__uuidof(IDWriteTextLayout2), reinterpret_cast<void**>(&l2)))) { l2->SetFontFallback(static_cast<IDWriteFontFallback*>(fallback_)); l2->Release(); } }
    DWRITE_TEXT_METRICS m{}; l->GetMetrics(&m); l->Release(); return {std::ceil(m.widthIncludingTrailingWhitespace), m.height};
}
Kit::Glyph Kit::glyph(std::string_view name) {
    if (const auto it = glyphs_.find(name); it != glyphs_.end()) return it->second;
    Glyph g; for (const auto& i : kIcons) if (name == i.name) g = {parse(d2_, i.stroke, false), parse(d2_, i.fill, true)};
    return glyphs_.emplace(std::string(name), g).first->second;
}
void Kit::icon(std::string_view name, Rect box, std::uint32_t v, float s, float w, float turn) {
    const float grid = name.starts_with("f.") ? 20.f : 14.f; if (grid == 20 && w == 1.15f) w = 1.25f;
    const Glyph g = glyph(name); D2D1_MATRIX_3X2_F old; rt_->GetTransform(&old);
    rt_->SetTransform(D2D1::Matrix3x2F::Rotation(turn, pt(grid / 2, grid / 2)) * D2D1::Matrix3x2F::Scale(s / grid, s / grid) * D2D1::Matrix3x2F::Translation(box.x + (box.w - s) / 2, box.y + (box.h - s) / 2) * *D2D1::Matrix3x2F::ReinterpretBaseType(&old));
    if (g.stroke) rt_->DrawGeometry(g.stroke, brush(v), w, round_);
    if (g.fill) rt_->FillGeometry(g.fill, brush(v));
    rt_->SetTransform(old);
}

// ---------------------------------------------------------------- 控件
namespace {
std::uint32_t fade(std::uint32_t v, double a) { return (v & 0xFFFFFF00u) | static_cast<std::uint32_t>(std::lround((v & 255) * clamp01(a))); }
// CSS interpolates translucent fills in premultiplied colour space.
std::uint32_t mix_fill(std::uint32_t a, std::uint32_t b, double t) {
    if (t <= 0) return a;
    if (t >= 1) return b;
    const double wa = (a & 255) * (1 - t), wb = (b & 255) * t;
    if (wa + wb <= 0) return 0;
    return (blend(a, b, wb / (wa + wb)) & 0xFFFFFF00u) | static_cast<std::uint32_t>(std::lround(wa + wb));
}
// 按下也会驱动 hover。两者同时升降时，直接在静止色与按下色之间过渡，
// 只让尚未按下的那部分显示悬停色，避免快速点击或带按移出时闪过第三种颜色。
std::uint32_t felt(std::uint32_t rest, std::uint32_t hover, std::uint32_t press, const Feel& s) {
    const double active = std::max(s.hover, s.press);
    if (active <= 0) return rest;
    return mix_fill(rest, mix_fill(hover, press, s.press / active), active);
}
// 图标按钮和整行入口直接叠在原表面上，不再补一层按钮底。
std::uint32_t surface_feedback(const Colors& c, const Feel& s) {
    return felt(0u, fade(c.button_hover, .55), fade(c.button_press, .75), s);
}
}  // namespace

// CSS inset 0 -depth 0: the region between the lower corners and the same
// contour translated upwards. A rectangular clip leaves blunt ends at 125% DPI.
void Kit::inset_shadow(Rect r, float depth, std::uint32_t rgba) {
    constexpr float q = size::control_radius;
    if (r.w < 2 * q || r.h < q + depth) return;
    const auto key = std::pair{r.w, depth};
    const auto found = inset_paths_.find(key);
    ID2D1PathGeometry* path = found != inset_paths_.end() ? found->second : nullptr;
    if (!path) {
        const auto fallback = [&] { fill({r.x + q, r.bottom() - depth, r.w - 2 * q, depth}, 0, rgba); };
        ID2D1GeometrySink* sink = nullptr;
        if (FAILED(d2_->CreatePathGeometry(&path))) return fallback();
        if (FAILED(path->Open(&sink))) { drop(path); return fallback(); }
        constexpr float k = q * .55228475f;
        const float w = r.w;
        sink->BeginFigure(pt(0, -q), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddBezier(D2D1::BezierSegment(pt(0, k - q), pt(q - k, 0), pt(q, 0)));
        sink->AddLine(pt(w - q, 0));
        sink->AddBezier(D2D1::BezierSegment(pt(w - q + k, 0), pt(w, k - q), pt(w, -q)));
        sink->AddLine(pt(w, -q - depth));
        sink->AddBezier(D2D1::BezierSegment(pt(w, k - q - depth), pt(w - q + k, -depth), pt(w - q, -depth)));
        sink->AddLine(pt(q, -depth));
        sink->AddBezier(D2D1::BezierSegment(pt(q - k, -depth), pt(0, k - q - depth), pt(0, -q - depth)));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        const auto result = sink->Close();
        drop(sink);
        if (FAILED(result)) { drop(path); return fallback(); }
        if (inset_paths_.size() >= 64) {
            drop(inset_paths_.begin()->second);
            inset_paths_.erase(inset_paths_.begin());
        }
        inset_paths_.emplace(key, path);
    }
    D2D1_MATRIX_3X2_F saved;
    rt_->GetTransform(&saved);
    rt_->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.bottom()) * *D2D1::Matrix3x2F::ReinterpretBaseType(&saved));
    rt_->FillGeometry(path, brush(rgba));
    rt_->SetTransform(saved);
}

void Kit::button(Rect r, std::wstring_view label, Fill f, Feel s, std::string_view tail) {
    const float q = size::control_radius; std::uint32_t back, ink = c_.text;
    const bool contrast = (c_.button_edge & 255u) == 255u;
    if (contrast && s.enabled && (f == Fill::accent || s.hover > 0 || s.press > 0)) {
        back = c_.accent;
        ink = c_.on_accent;
    } else if (f == Fill::accent) {
        back = !s.enabled ? c_.accent_off : felt(c_.accent, c_.accent_hover, c_.accent_press, s);
        ink = !s.enabled ? c_.on_accent_off : c_.on_accent;
        if (!s.enabled && !contrast) {
            back = fade(c_.accent_off, dark_ ? .55 : .45);
            ink = c_.text2;
        }
    } else if (f == Fill::subtle) {
        back = !s.enabled ? 0 : felt(0, c_.fill, c_.fill_press, s);
        ink = !s.enabled ? c_.text3 : mix_fill(c_.text, c_.text2, s.press);
    } else {
        back = !s.enabled ? (contrast ? c_.button : fade(c_.button, .5)) : felt(c_.button, c_.button_hover, c_.button_press, s);
        ink = !s.enabled ? c_.text3 : contrast ? c_.button_edge : mix_fill(c_.text, c_.text2, s.press);
    }
    if (back & 255) fill(r, q, back);
    if (f != Fill::subtle && !(f == Fill::accent && !s.enabled)) {
        if (!s.enabled || contrast) {
            border(r, q, s.enabled ? c_.button_edge : c_.hair);
            if (contrast && s.enabled && s.press > 0) border(r.inset(1), q - 1, c_.on_accent);
        } else if (f == Fill::accent) {
            border(r, q, c_.accent_edge);
        } else {
            // Keep one continuous rim over the backdrop, including during a press.
            border(r, q, felt(c_.button_edge, c_.button_edge_hover, c_.button_edge, s));
        }
    }
    // 常态宽度由布局预留完整内边距。宽度被钳制时，省略号也要留在圆角以内。
    const float room = r.w - 2 * q;
    if (room <= 0) return;
    if (tail.empty()) return text(label, kBody, {r.x + q, r.y, room, r.h}, ink, Align::center);
    if (room < 18) return icon(tail, r, ink, std::min(room, 12.f));
    const float w = std::min(measure(label, kBody).w, room - 18);
    const float x = r.x + (r.w - w - 18) / 2;
    if (w > 0) text(label, kBody, {x, r.y, w + 2, r.h}, ink);
    icon(tail, {x + w + 6, r.y, 12, r.h}, ink, 12);
}
void Kit::icon_button(Rect r, std::string_view name, Feel s, std::uint32_t v, float g, float turn) {
    if ((c_.button_edge & 255u) == 255u) {
        const bool hot = s.enabled && (s.hover > 0 || s.press > 0);
        if (name.empty()) {
            // The caller owns the label colour when this is only a background.
            if (hot) border(r, size::control_radius, c_.text, s.press > 0 ? 2.f : 1.f);
            return;
        }
        if (hot) fill(r, size::control_radius, c_.accent);
        icon(name, r, !s.enabled ? c_.text3 : hot ? c_.on_accent : c_.text, g, 1.15f, turn);
        return;
    }
    if (s.enabled && (s.hover > 0 || s.press > 0)) fill(r, size::control_radius, surface_feedback(c_, s));
    if (name.empty()) return;
    const std::uint32_t ink = v ? v : c_.text; icon(name, r, !s.enabled ? fade(c_.text3, .6) : blend(ink, c_.text2, s.press), g, 1.15f, turn);
}
void Kit::toggle(float x, float y, double on, Feel s, double color, float growth, float squeeze) {
    const Rect r{x, y, size::toggle_w, size::toggle_h}; const float q = size::toggle_h / 2; const bool off = !s.enabled;
    const double u = clamp01(color < 0 ? on : color);
    const bool muted = off && (c_.hair & 255u) != 255u; // Preserve opaque high-contrast system colours.
    const auto track = muted ? 0x80808059u : off ? c_.accent_off : blend(c_.accent, c_.accent_hover, s.hover);
    fill(r, q, mix_fill(muted ? 0u : c_.box, track, u));
    if (u < 1) border(r, q, fade(off ? c_.hair : c_.ring, 1 - u));
    // 旋钮：静止 12，悬停 14，按下拉成 17 × 14，朝着要去的方向伸长
    const float grow = off ? 0 : growth < 0 ? std::max(s.hover, s.press) : growth;
    const float squash = off ? 0 : squeeze < 0 ? s.press : squeeze;
    const float h = size::knob + (size::knob_hover - size::knob) * grow;
    const float w = h + (size::knob_press_w - size::knob_press_h) * squash;
    const float cx = static_cast<float>(lerp(x + 10, x + 30, on)), lean = squash * 1.5f * static_cast<float>(1 - 2 * on);
    const auto knob = muted ? fade(c_.text3, .7) : off ? (u > .5 ? c_.on_accent_off : c_.text3) : mix_fill(c_.text2, c_.on_accent, u);
    fill({cx - w / 2 + lean, y + 10 - h / 2, w, h}, h / 2, knob);
}
void Kit::check(float x, float y, double on, Feel s, float n, double color) {
    const Rect r{x, y, n, n}; const bool off = !s.enabled; const double u = clamp01(on);
    const bool muted = off && (c_.hair & 255u) != 255u;
    const auto face = muted ? 0x80808066u : off ? c_.accent_off : blend(c_.accent, c_.accent_hover, s.hover);
    const double color_progress = clamp01(color < 0 ? on : color);
    fill(r, size::check_radius, mix_fill(muted ? 0u : mix_fill(c_.box, c_.fill, s.hover), face, color_progress));
    if (muted) border(r, size::check_radius, c_.hair);
    else if (color_progress < 1) border(r, size::check_radius, fade(off ? c_.hair : c_.ring, 1 - color_progress));
    if (u <= 0) return;
    // 勾分两笔：先短后长，按弧长画到 u
    const float k = n * .6f / 14, ox = x + n * .2f, oy = y + n * .2f; const Pt a{ox + 2.6 * k, oy + 7.6 * k}, b{ox + 5.6 * k, oy + 10.6 * k}, c{ox + 11.4 * k, oy + 3.8 * k};
    const double l1 = std::hypot(b.x - a.x, b.y - a.y), l2 = std::hypot(c.x - b.x, c.y - b.y), d = u * (l1 + l2); std::vector<Pt> p{a};
    if (d < l1) p.push_back({a.x + (b.x - a.x) * d / l1, a.y + (b.y - a.y) * d / l1}); else { p.push_back(b); const double t = (d - l1) / l2; p.push_back({b.x + (c.x - b.x) * t, b.y + (c.y - b.y) * t}); }
    stroke(p, {0, 0}, off && !muted ? c_.on_accent_off : c_.on_accent, 1.7f * k);
}
void Kit::radio(float x, float y, double on, Feel s) {
    const Rect r{x, y, size::check, size::check}; const bool off = !s.enabled; const double u = clamp01(on);
    const bool muted = off && (c_.hair & 255u) != 255u;
    const auto face = muted ? 0x80808066u : off ? c_.accent_off : blend(c_.accent, c_.accent_hover, s.hover);
    fill(r, size::check / 2, mix_fill(muted ? 0u : mix_fill(c_.box, c_.fill, s.hover), face, u));
    if (muted) border(r, size::check / 2, c_.hair);
    else if (u < 1) border(r, size::check / 2, fade(off ? c_.hair : c_.ring, 1 - u));
    if (u <= 0) return;
    const float d = static_cast<float>(lerp(4, size::radio_dot + 2 * s.hover - 4 * s.press, u));
    fill({x + 10 - d / 2, y + 10 - d / 2, d, d}, d / 2, fade(off && !muted ? c_.on_accent_off : c_.on_accent, u));
}
void Kit::combo(Rect r, std::wstring_view label, Feel s) {
    button(r, L"", Fill::standard, s);
    const bool contrast = (c_.button_edge & 255u) == 255u;
    const auto ink = !s.enabled ? c_.text3 : !contrast ? mix_fill(c_.text, c_.text2, s.press) :
                     (s.hover > 0 || s.press > 0) ? c_.on_accent : c_.button_edge;
    // 与 card_combo_width 一致。长选项也要在省略号与下拉箭头之间留出 14 DIP。
    const float room = r.w - size::combo_padding;
    if (room > 0) text(label, kBody, {r.x + size::combo_left, r.y, room, r.h}, ink);
    icon("down", {r.right() - size::combo_right - size::combo_arrow, r.y, size::combo_arrow, r.h},
         !s.enabled || contrast ? ink : c_.text2, size::combo_arrow, 1.5f);
}
void Kit::field(Rect r, std::wstring_view value, std::wstring_view hint, bool focused, bool error, bool secret,
                State s, double emphasis) {
    focused = focused && s != State::disabled;
    const float q = size::control_radius;
    const auto face = field_background(c_, focused);
    fill(r, q, face);
    const bool transition = !error && s != State::disabled && (c_.field_edge & 255u) != 255u &&
                            emphasis >= 0 && emphasis <= 1 && emphasis != double(focused);
    if (transition) {
        border(r, q, mix_fill(c_.field_edge, c_.hair, emphasis));
        const auto bottom = blend(face, c_.field_edge_bottom | 255u, (c_.field_edge_bottom & 255u) / 255.);
        inset_shadow(r, 1, bottom);
        inset_shadow(r, 2, fade(c_.accent, emphasis));
    } else if (focused || error) {
        border(r, q, c_.hair);
        inset_shadow(r, 2, error ? c_.bad_text : c_.accent);
    } else {
        border(r, q, c_.field_edge);
        // 直接按不透明编辑底计算一条底线，避免与外框叠色，圆角仍随原轮廓。
        if ((c_.field_edge & 255u) != 255u)
            inset_shadow(r, 1, blend(face, c_.field_edge_bottom | 255u, (c_.field_edge_bottom & 255u) / 255.));
    }
    const Rect in{r.x + size::field_pad, r.y, r.w - 2 * size::field_pad, r.h - 1};
    const auto ink = s == State::disabled ? c_.text3 : c_.text;
    if (value.empty()) text(hint, kBody, in, s == State::disabled ? c_.text3 : c_.text2);
    else if (secret) {
        for (std::size_t i = 0; i < std::min<std::size_t>(value.size(), 24); ++i) {
            const double x = in.x + 3 + static_cast<double>(i) * 8.5;
            if (x + 2.6 > in.right()) break;
            disc(x, in.y + in.h / 2, 2.6, ink);
        }
    } else text(value, kBody, in, ink);
}
void Kit::tab(Rect r, std::string_view g, std::wstring_view label, double on, Feel s, bool current, bool underline) {
    const std::uint32_t v = blend(blend(c_.text2, c_.text, std::max<double>(on, s.hover)), c_.text3, current ? 0 : s.press); icon(g, {r.x + size::tab_pad, r.y, size::icon, r.h}, v);
    constexpr float lead = size::tab_pad + size::icon + 8;
    if (r.w > lead)
        text(label, current || on == 1 ? kBodyStrong : kBody, {r.x + lead, r.y, r.w - lead, r.h}, v);
    if (underline && on > 0) { const float w = size::tab_underline_w * static_cast<float>(on); pill(r.x + r.w / 2 - w / 2, r.bottom() - size::tab_underline_h, w); }
}
void Kit::pill(float x, float y, float w) { fill({x, y, w, size::tab_underline_h}, 1.5f, c_.accent); }
void Kit::row_back(Rect r, double selected, Feel s) {
    const double u = clamp01(selected);
    if (u > 0 || s.hover > 0 || s.press > 0)
        fill(r, size::control_radius, felt(fade(c_.fill, u), c_.fill, c_.fill_press, s));
    if (u > 0) { const float h = size::accent_bar_h * static_cast<float>(u) * (1 - .35f * s.press); fill({r.x, r.y + r.h / 2 - h / 2, size::accent_bar_w, h}, 1.5f, c_.accent); }     // 指示条从中间长出来，按下时缩短
}
void Kit::menu_item(Rect r, std::wstring_view label, std::wstring_view key, bool lead, bool checked, Feel s, std::string_view g) {
    if (s.enabled && (s.hover > 0 || s.press > 0)) fill(r, size::control_radius, felt(0u, c_.fill, c_.fill_press, s));
    const float x = r.x + size::menu_text_pad + (lead ? size::menu_icon_column : 0); const std::uint32_t v = !s.enabled ? c_.text3 : blend(c_.text, c_.text2, s.press);
    if (checked) icon("check", {r.x + size::menu_text_pad + 2, r.y, 12, r.h}, v, 12, 1.6f); else if (!g.empty()) icon(g, {r.x + size::menu_text_pad, r.y, 16, r.h}, v, 16);
    // 工作区宽度不够时先让出快捷键一列，避免省略号与快捷键重合。
    const float right = r.right() - size::menu_text_pad;
    float room = right - x;
    if (!key.empty()) {
        const float w = measure(key, kCaption).w + 1;
        if (room >= w + 12 + 2 * kBody.size * ts_) {
            text(key, kCaption, {right - w, r.y, w, r.h}, !s.enabled ? c_.text3 : c_.text2, Align::right);
            room -= w + 12;
        }
    }
    if (room > 0) text(label, kBody, {x, r.y, room, r.h}, v);
}
void Kit::link(Rect r, std::wstring_view label, Feel s, Align a, const Text& t) {
    const std::uint32_t v = !s.enabled ? c_.text3 : blend(c_.accent_text, c_.text2, s.press); text(label, t, r, v, a);
    if (s.enabled && s.hover > 0) {
        const float w = std::min(measure(label, t).w, r.w);
        const float x = a == Align::right ? r.right() - w : a == Align::center ? r.x + (r.w - w) / 2 : r.x;
        const float y = std::min(r.bottom() - 1, std::round(r.y + r.h / 2 + t.size * ts_ * .62f));
        rule(x, x + w, y, fade(v, s.hover));
    }
}
void Kit::card(Rect r) { fill(r, size::card_radius, c_.card); border(r, size::card_radius, c_.card_edge); }
void Kit::card_row(Rect r, Feel s, bool first, bool last) {
    if (!s.enabled || (s.hover <= 0 && s.press <= 0)) return;
    if ((c_.card_edge & 255u) == 255u) {
        border(r.inset(2), size::control_radius, c_.text, s.press > 0 ? 2.f : 1.f);
        return;
    }
    const auto layer = surface_feedback(c_, s);
    constexpr float radius = size::card_radius - 1;
    const float top = r.y + 1, bottom = r.bottom() - (last ? 1 : 0);
    const float start = first ? top : top - radius;
    rt_->PushAxisAlignedClip(D2D1::RectF(r.x, top, r.right(), bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    fill({r.x + 1, start, r.w - 2, bottom - start + (last ? 0 : radius)}, radius, layer);
    rt_->PopAxisAlignedClip();
}
void Kit::sheet_foot(Rect r, float q) {
    rt_->PushAxisAlignedClip(D2D1::RectF(r.x, r.y, r.right(), r.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    fill({r.x, r.y - q, r.w, r.h + q}, q, c_.bar);
    rt_->PopAxisAlignedClip();
    rule(r.x, r.right(), r.y, c_.card_edge);
}
void Kit::step(float x, float y, int n) {
    // Only the numbered marker is fixed at 20 DIP. Keep its digit inside the ring
    // without constraining the adjacent instructions, which follow the system scale.
    constexpr float diameter = 20;
    Text digit = kCaption;
    const float fit = std::min(1.f, diameter / (digit.line * ts_));
    digit.size *= fit;
    digit.line *= fit;
    const Rect mark{x, y, diameter, diameter};
    border(mark, diameter / 2, c_.ring);
    text(std::to_wstring(n), digit, mark, c_.text2, Align::center);
}
void Kit::key_cap(Rect r, std::wstring_view label) {
    button(r, L"", Fill::standard, State::rest);
    text(label, kCaption, r, c_.text, Align::center);
}
void Kit::busy_bar(Rect r, double t) {
    fill(r, 0, c_.fill_press); const double u = std::fmod(t, 1.6) / 1.6, e = u < .5 ? 2 * u * u : 1 - 2 * (1 - u) * (1 - u); const float w = r.w * .3f, x = r.x - w * 1.1f + static_cast<float>(e) * (r.w + 1.2f * w);
    rt_->PushAxisAlignedClip(D2D1::RectF(r.x, r.y, r.right(), r.bottom()), D2D1_ANTIALIAS_MODE_ALIASED); fill({x, r.y, w, r.h}, r.h / 2, c_.accent); rt_->PopAxisAlignedClip();
}
void Kit::busy_ring(float cx, float cy, float q, double t) { std::vector<Pt> p; const double a = std::fmod(t, .9) / .9 * 2 * kPi; for (int i = 0; i <= 24; ++i) { const double u = a + i / 24.0 * kPi; p.push_back({cx + q * std::cos(u), cy + q * std::sin(u)}); } stroke(p, {0, 0}, c_.accent, 2); }
void Kit::progress(Rect r, double v) { fill(r, r.h / 2, c_.fill_press); fill({r.x, r.y, r.w * static_cast<float>(clamp01(v)), r.h}, r.h / 2, c_.accent); }
void Kit::focus_ring(Rect r, float q) { const float o = size::focus_offset; border(r.inset(-o - size::focus_outer), q + o + size::focus_outer, c_.focus, size::focus_outer); border(r.inset(-o), q + o, c_.focus_inner, size::focus_inner); }
void Kit::caption_glyph(int kind, float cx, float cy, std::uint32_t v) {
    float dx = 96, dy = 96; rt_->GetDpi(&dx, &dy); const float px = dx / 96;
    const auto snap = [px](float q) { return std::round(q * px) / px; };                              // 左上角落在物理像素上，1 像素的线才不发虚
    const float x = snap(cx - 5), y = snap(cy - 5), one = std::max(1.f, std::floor(px)) / px;
    const auto bar = [&](float l, float t, float r, float b) { rt_->FillRectangle(D2D1::RectF(l, t, r, b), brush(v)); };
    if (kind == 0) bar(x, snap(cy), x + 10, snap(cy) + one);
    else if (kind == 1) { bar(x, y, x + 10, y + one); bar(x, y + 10 - one, x + 10, y + 10); bar(x, y, x + one, y + 10); bar(x + 10 - one, y, x + 10, y + 10); }
    else if (kind == 2) { const float a = y + 2, r = x + 8; bar(x, a, r, a + one); bar(x, y + 10 - one, r, y + 10); bar(x, a, x + one, y + 10); bar(r - one, a, r, y + 10); bar(x + 2, y, x + 10, y + one); bar(x + 10 - one, y, x + 10, y + 8); }
    else { rt_->DrawLine(pt(x + .5, y + .5), pt(x + 9.5, y + 9.5), brush(v), one * 1.05f); rt_->DrawLine(pt(x + 9.5, y + .5), pt(x + .5, y + 9.5), brush(v), one * 1.05f); }
}
void Kit::caption_bar(Rect r, std::wstring_view title, bool active, bool sizes, bool maximized, int hot, bool pressed) {
    text(title, kCaption, {r.x + 36, r.y, r.w - 36 - 146, r.h}, active ? c_.text : c_.text3);        // 左侧 12–28 留给 16 DIP 应用图标
    const int n = sizes ? 3 : 1;
    for (int i = 0; i < n; ++i) {
        const int kind = sizes ? i : 2; const Rect b{r.right() - size::caption_button_width * static_cast<float>(n - i), r.y, size::caption_button_width, size::titlebar}; const bool on = hot == kind;
        if (on) fill(b, 0, kind == 2 ? (pressed ? 0xB3271CFF : 0xC42B1CFF) : pressed ? c_.fill_press : c_.fill);
        const float x = std::round(b.x + 18), y = b.y + 11; const std::uint32_t v = on && kind == 2 ? 0xFFFFFFFF : active ? c_.text : c_.text3;
        if (kind == 0) rt_->FillRectangle(D2D1::RectF(x, y + 5, x + 10, y + 6), brush(v));
        else if (kind == 1) { if (maximized) { border({x, y + 2, 8, 8}, 1, v); rt_->DrawLine(pt(x + 2.5, y + .5), pt(x + 9.5, y + .5), brush(v)); rt_->DrawLine(pt(x + 9.5, y + .5), pt(x + 9.5, y + 7.5), brush(v)); } else border({x, y, 10, 10}, 1, v); }
        else { rt_->DrawLine(pt(x, y), pt(x + 10, y + 10), brush(v)); rt_->DrawLine(pt(x + 10, y), pt(x, y + 10), brush(v)); }
    }
}
void Kit::pip(float x, float y, Tone t, bool unknown) { if (unknown) ring(x, y, 2.4, c_.text3, 1.25f); else disc(x, y, 3, t == Tone::warn || t == Tone::bad ? c_.warn : c_.text); }
void Kit::badge(float x, float y) { disc(x, y, 3, c_.accent); }

// ---------------------------------------------------------------- 线
void Kit::disc(double x, double y, double r, std::uint32_t v, float a) { if (r > 0) rt_->FillEllipse(D2D1::Ellipse(pt(x, y), static_cast<float>(r), static_cast<float>(r)), brush(v, a)); }
void Kit::ring(double x, double y, double r, std::uint32_t v, float w, float a) { if (r > 0) rt_->DrawEllipse(D2D1::Ellipse(pt(x, y), static_cast<float>(r), static_cast<float>(r)), brush(v, a), w); }
ID2D1PathGeometry* Kit::polyline(const std::vector<Pt>& p, Pt at, double k) {
    ID2D1PathGeometry* g = nullptr; ID2D1GeometrySink* s = nullptr; if (p.size() < 2 || FAILED(d2_->CreatePathGeometry(&g))) return nullptr;
    if (SUCCEEDED(g->Open(&s))) {
        s->BeginFigure(pt(at.x + p[0].x * k, at.y + p[0].y * k), D2D1_FIGURE_BEGIN_HOLLOW); Pt q = p[0];
        for (std::size_t i = 1; i < p.size(); ++i) {
            if (i + 1 < p.size()) {                                                // 跳过重合的点和同一直线上的点，绷直的线只剩两个顶点
                const double ax = p[i].x - q.x, ay = p[i].y - q.y, bx = p[i + 1].x - p[i].x, by = p[i + 1].y - p[i].y;
                if (std::hypot(ax, ay) < 0.01 || (std::abs(ax * by - ay * bx) < 1e-4 * std::max(1.0, std::hypot(ax, ay)) && ax * bx + ay * by >= 0)) continue;
            }
            s->AddLine(pt(at.x + p[i].x * k, at.y + p[i].y * k)); q = p[i];
        }
        s->EndFigure(D2D1_FIGURE_END_OPEN); s->Close(); s->Release();
    }
    return g;
}
void Kit::stroke(const std::vector<Pt>& p, Pt at, std::uint32_t v, float w, float a, double k, bool dotted) { if (ID2D1PathGeometry* g = polyline(p, at, k)) { rt_->DrawGeometry(g, brush(v, a), w, dotted ? dots_ : round_); g->Release(); } }

namespace { std::uint32_t tone_color(const Colors& c, Tone t) { return t == Tone::ok ? c.ok : t == Tone::bad ? c.bad : t == Tone::warn ? c.warn : c.text; } }

void Kit::history_stroke(std::span<const HistoryCut> cuts, const SignalLine& line, Pt origin, double scale,
                         std::uint32_t ink, float width) {
    const auto y = origin.y + line.y * scale;
    const auto end = line.xd() - 5;
    double start = 0;
    const auto segment = [&](double stop) {
        if (stop > start) rt_->DrawLine(pt(origin.x + start * scale,y), pt(origin.x + stop * scale,y),
                                        brush(ink), width, round_);
    };
    for (const auto& cut : cuts) {
        segment(std::min(end,cut.first));
        start = std::max(start,cut.last);
        if (start >= end) return;
    }
    segment(end);
}

void Kit::signal(const SignalLine& l, Pt o, Tone tone, int focus, std::span<const HistoryCut> cuts,
                 const std::array<double, 3>* emphasis) {
    const auto selected = [&](int i) { return emphasis ? (*emphasis)[static_cast<std::size_t>(i)] : double(focus == i); };
    const bool ok = l.at == Break::ok && tone == Tone::ok; const double y = o.y + l.y;
    // A timeline without incidents is still an axis. Only the right socket reports live status.
    if (l.past.to > 0 || !cuts.empty()) {
        history_stroke(cuts,l,o,1,c_.text,1.5f);
    } else {
        const auto p = l.points();
        if (l.flare > 0) disc(o.x + l.xd(), y, l.flare_radius(), c_.ok, static_cast<float>(l.flare_alpha()));
        stroke(p, o, c_.text, 1.5f);
        if (const auto d = l.dots(); !d.empty()) stroke(d, o, c_.text3, 1.8f, static_cast<float>(l.sag.v), 1, true);
        if (l.nodes.v > 0) {
            disc(o.x + l.x1(), y, (3 + 1.2 * selected(0)) * l.nodes.v, c_.text);
            const double r = (3 + 1.2 * selected(1)) * l.nodes.v * l.middle.v; if (l.at == Break::net) ring(o.x + l.x2(), y, r, c_.text3, 1.5f); else disc(o.x + l.x2(), y, r, c_.text);
        }
        if (l.loose()) disc(o.x + p.back().x, o.y + p.back().y, 2.8, tone_color(c_, tone));
    }
    const double r = 4.2 + selected(2); if (ok) disc(o.x + l.xd(), y, r + .75, c_.ok); else ring(o.x + l.xd(), y, r, c_.text3, 1.5f);
}
void Kit::history_mark(Pt o, double x, bool selected, bool dimmed) { const double h = selected ? 6 : 3.5; rt_->DrawLine(pt(o.x + x, o.y + 20 - h), pt(o.x + x, o.y + 20 + h), brush(c_.warn, dimmed ? .55f : 1), 1.6f, round_); }
void Kit::tray(const TrayMark& m, Pt o, std::uint32_t v, double amplitude) { stroke(m.strand(amplitude), o, v, static_cast<float>(TrayMark::pen)); if (m.solid()) disc(o.x + TrayMark::dot_x, o.y + m.y(), TrayMark::dot, v); else ring(o.x + TrayMark::dot_x, o.y + m.y(), TrayMark::ring, v, static_cast<float>(TrayMark::ring_pen)); }
void Kit::tray_chevron(Pt c, double a, std::uint32_t v, Edge e) {
    const double s = e == Edge::bottom || e == Edge::right ? 1 : -1; std::vector<Pt> p = e == Edge::left || e == Edge::right ? std::vector<Pt>{{-2 * s, -4}, {2 * s, 0}, {-2 * s, 4}} : std::vector<Pt>{{-4, -2 * s}, {0, 2 * s}, {4, -2 * s}};
    stroke(p, c, v, 1.5f, static_cast<float>(a));
}
void Kit::flight(const FlightFrame& f, const SignalLine& l, Tone tone, std::uint32_t tray, std::span<const HistoryCut> cuts) {
    const double g = 1 - f.ink; const std::uint32_t ink = blend(tray, c_.text, g); const auto at = [&](double x) { return Pt{f.origin.x + x * f.k, f.origin.y + l.y * f.k}; };
    if (cuts.empty()) stroke(f.strand, {}, ink, static_cast<float>(f.pen));
    else history_stroke(cuts,l,f.origin,f.k,ink,static_cast<float>(f.pen));
    const bool live = l.past.to == 0 && cuts.empty();
    if (live && f.settle > 0) {
        const double n = l.nodes.v * f.settle; const Pt a = at(l.x1()), b = at(l.x2());
        if (n > .02) {
            disc(a.x, a.y, (f.focused_station == 0 ? 4.2 : 3) * n * f.k, ink);
            const auto r = (f.focused_station == 1 ? 4.2 : 3) * n * l.middle.v * f.k;
            if (l.at == Break::net) ring(b.x, b.y, r, c_.text3, static_cast<float>(1.5 * f.k));
            else disc(b.x, b.y, r, ink);
        }
        if (const auto d = l.dots(); !d.empty()) stroke(d, f.origin, c_.text3, static_cast<float>(1.8 * f.k), static_cast<float>(f.settle * l.sag.v), f.k, true);
    }
    if (live && l.loose()) disc(f.strand.back().x, f.strand.back().y, f.tip_radius, blend(tray, tone_color(c_, tone), g));
    if (f.socket_fill >= 0) {
        const auto color = blend(tray, tone == Tone::ok ? c_.ok : c_.text3, g);
        const auto radius = f.socket_radius - .5 * f.ring_pen;
        if (f.socket_fill > 0) disc(f.socket.x, f.socket.y, radius, color, static_cast<float>(f.socket_fill));
        ring(f.socket.x, f.socket.y, radius, color, static_cast<float>(f.ring_pen));
    }
    else if (f.filled) disc(f.socket.x, f.socket.y, f.socket_radius, blend(tray, tone == Tone::ok ? c_.ok : c_.text, g));
    else ring(f.socket.x, f.socket.y, f.socket_radius, blend(tray, c_.text3, g), static_cast<float>(f.ring_pen));
}

}  // namespace szu::design
