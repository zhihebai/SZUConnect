#include "canvas.hpp"
#include "szu_kit.hpp"
#include "theme.hpp"

#include <cstdlib>
#include <cwchar>
#include <algorithm>
#include <utility>

#include "shared_icons.hpp"
#include "shared_tokens.hpp"
#include "szu/win/text.hpp"
#include "text_rendering_policy.hpp"

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwrite.lib")

using Microsoft::WRL::ComPtr;

namespace szu::app {
namespace {
struct FontSpec { float size; int weight; bool heading = false; bool mono = false; };
FontSpec font_spec(TextStyle style, bool compact) {
    switch (style) {
        case TextStyle::hero: return {tokens::kFontHeroSize, tokens::kFontHeroWeight, true};
        case TextStyle::panel_title: return {tokens::kFontPanelTitleSize, tokens::kFontPanelTitleWeight, true};
        case TextStyle::title: return {compact ? tokens::kFontPanelTitleSize : tokens::kFontTitleSize, tokens::kFontTitleWeight, true};
        case TextStyle::headline: return {compact ? 16.0f : tokens::kFontHeadlineSize, tokens::kFontHeadlineWeight, true};
        case TextStyle::body_strong: return {tokens::kFontBodySize, 600};
        case TextStyle::callout: return {compact ? tokens::kFontBodySize : tokens::kFontCalloutSize, tokens::kFontCalloutWeight};
        case TextStyle::callout_strong: return {compact ? tokens::kFontBodySize : tokens::kFontCalloutStrongSize, tokens::kFontCalloutStrongWeight};
        case TextStyle::caption: return {tokens::kFontCaptionSize, tokens::kFontCaptionWeight};
        case TextStyle::caption_strong: return {tokens::kFontCaptionSize, 600};
        case TextStyle::mono: return {compact ? tokens::kFontCaptionSize : tokens::kFontCalloutSize, 400, false, true};
        default: return {tokens::kFontBodySize, tokens::kFontBodyWeight};
    }
}
}  // namespace

Canvas::Canvas() = default;
Canvas::~Canvas() = default;

design::Kit& Canvas::kit(const Palette& p) {
    if (!kit_ || kit_dark_ != p.dark || kit_contrast_ != p.high_contrast ||
        kit_glass_ != p.glass_ink || kit_scale_ != text_scale_) {
        kit_dark_ = p.dark; kit_contrast_ = p.high_contrast; kit_scale_ = text_scale_;
        kit_glass_ = p.glass_ink;
        auto colors = p.high_contrast ? design::system_colors() : p.dark ? design::kDark : design::kLight;
        if (!p.high_contrast) colors.flyout_edge = p.panel_rim;
        if (p.glass_ink && !p.high_contrast) {
            colors.text2 = p.glass_secondary;
            colors.accent_text = p.glass_link;
            colors.field = p.glass_field;
            colors.field_focus = p.glass_field_focus;
        }
        if (glass_cards_ && !p.high_contrast) {
            colors.card = p.tool_card;
            colors.foot = p.tool_footer;
        }
        kit_ = std::make_unique<design::Kit>(target_.Get(), dwrite_.Get(), colors, p.dark, design::Fonts{}, text_scale_);
    }
    return *kit_;
}

bool Canvas::init(const Canvas* source) {
    // The projection runs on the host's UI thread. Only device-independent
    // resources are shared, never edit state, text layouts or painted content.
    if (source && source->d2d_ && source->dwrite_) {
        d2d_ = source->d2d_;
        dwrite_ = source->dwrite_;
        round_stroke_ = source->round_stroke_;
        dot_stroke_ = source->dot_stroke_;
        family_ = source->family_;
        primary_font_has_cjk_ = source->primary_font_has_cjk_;
        font_metrics_ = source->font_metrics_;
        return true;
    }
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.GetAddressOf()))) return false;
    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite_.GetAddressOf()))))
        return false;
    d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                        D2D1_LINE_JOIN_ROUND),
                            nullptr, 0, round_stroke_.GetAddressOf());
    constexpr float pattern[]{0.0f, 6.0f / 1.8f};
    d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                            D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND, 10, D2D1_DASH_STYLE_CUSTOM),
                            pattern, 2, dot_stroke_.GetAddressOf());
    // Prefer an installed Chinese UI family rather than relying on the Latin
    // family's implicit CJK fallback. The fallback remains usable on minimal OS images.
    ComPtr<IDWriteFontCollection> fonts;
    dwrite_->GetSystemFontCollection(fonts.GetAddressOf(), FALSE);
    std::wstring first_available;
    for (const auto family : tokens::kFontFamilies) {
        const std::wstring name = win::widen(family);
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(name.c_str(), &index, &exists)) && exists) {
            if (first_available.empty()) first_available = name;
            ComPtr<IDWriteFontFamily> font_family;
            ComPtr<IDWriteFont> font;
            BOOL deep = FALSE, cross = FALSE, field = FALSE;
            if (SUCCEEDED(fonts->GetFontFamily(index, font_family.GetAddressOf())) && font_family &&
                SUCCEEDED(font_family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                    DWRITE_FONT_STYLE_NORMAL, font.GetAddressOf())) && font &&
                SUCCEEDED(font->HasCharacter(L'深', &deep)) && deep &&
                SUCCEEDED(font->HasCharacter(L'十', &cross)) && cross &&
                SUCCEEDED(font->HasCharacter(L'田', &field)) && field) {
                family_ = name;
                primary_font_has_cjk_ = true;
                break;
            }
        }
    }
    if (family_.empty()) family_ = first_available.empty() ? L"Segoe UI" : first_available;
    font_metrics_.clear();
    for (const auto& name : {family_, std::wstring(L"Consolas")}) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        ComPtr<IDWriteFontFamily> font_family;
        if (!fonts || FAILED(fonts->FindFamilyName(name.c_str(), &index, &exists)) || !exists ||
            FAILED(fonts->GetFontFamily(index, font_family.GetAddressOf())) || !font_family) continue;
        for (const int weight : {400, 500, 600}) {
            ComPtr<IDWriteFont> font;
            if (FAILED(font_family->GetFirstMatchingFont(static_cast<DWRITE_FONT_WEIGHT>(weight), DWRITE_FONT_STRETCH_NORMAL,
                DWRITE_FONT_STYLE_NORMAL, font.GetAddressOf())) || !font) continue;
            FontFaceMetrics face;
            font->GetMetrics(&face.metrics);
            face.weight = static_cast<int>(font->GetWeight());
            if (face.metrics.designUnitsPerEm && face.metrics.ascent && face.metrics.descent)
                font_metrics_[{name, weight}] = face;
        }
    }
    return true;
}

void Canvas::release_target() {
    kit_.reset();   // 画刷属于旧的渲染目标，必须先释放
    retained_ = frame_valid_ = partial_frame_ = limit_next_frame_ = false;
    target_.Reset();
    content_layer_.Reset();
    window_target_.Reset();
    brush_.Reset();
    brand_icon_.reset();
    caption_icon_.reset();
}

bool Canvas::prepare_target() {
    refresh_text_rendering();
    if (FAILED(target_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0), brush_.GetAddressOf()))) {
        release_target();
        return false;
    }
    return true;
}

bool Canvas::attach(HWND hwnd, float dpi) {
    if (!d2d_ || !dwrite_) return false;
    hwnd_ = hwnd;
    dpi_ = dpi;
    release_target();
    RECT rc{};
    GetClientRect(hwnd, &rc);
    // Restrict successive signal frames to the line strip when the target retains its pixels.
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, translucent_ ? D2D1_ALPHA_MODE_PREMULTIPLIED : D2D1_ALPHA_MODE_IGNORE), dpi, dpi);
    auto hwnd_props = D2D1::HwndRenderTargetProperties(hwnd,
        D2D1::SizeU(static_cast<UINT32>(rc.right - rc.left), static_cast<UINT32>(rc.bottom - rc.top)),
        translucent_ ? D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS | D2D1_PRESENT_OPTIONS_IMMEDIATELY :
                       D2D1_PRESENT_OPTIONS_RETAIN_CONTENTS);
    retained_ = SUCCEEDED(d2d_->CreateHwndRenderTarget(props, hwnd_props, window_target_.GetAddressOf()));
    if (!retained_) {
        hwnd_props.presentOptions = D2D1_PRESENT_OPTIONS_NONE;
        if (FAILED(d2d_->CreateHwndRenderTarget(props, hwnd_props, window_target_.ReleaseAndGetAddressOf()))) return false;
    }
    target_ = window_target_;
    return prepare_target();
}

bool Canvas::use_backdrop(bool enable) {
    if (translucent_ == enable) return true;
    if (!hwnd_ || !window_target_) {
        if (!enable) translucent_ = false;
        return false;
    }
    translucent_ = enable;
    if (attach(hwnd_, dpi_)) return true;
    translucent_ = false;
    if (enable) attach(hwnd_, dpi_);
    return false;
}

bool Canvas::attach_bitmap(HWND hwnd, float dpi, IWICBitmap* bitmap) {
    if (!d2d_ || !dwrite_ || !bitmap || !(dpi > 0.0f)) return false;
    WICPixelFormatGUID format{};
    if (FAILED(bitmap->GetPixelFormat(&format)) ||
        (format != GUID_WICPixelFormat32bppBGR && format != GUID_WICPixelFormat32bppPBGRA)) return false;
    const auto alpha = format == GUID_WICPixelFormat32bppBGR ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, alpha), dpi, dpi);
    hwnd_ = hwnd;
    dpi_ = dpi;
    release_target();
    if (FAILED(d2d_->CreateWicBitmapRenderTarget(bitmap, &props, target_.GetAddressOf()))) return false;
    retained_ = true;
    return prepare_target();
}

void Canvas::resize(UINT width, UINT height) {
    frame_valid_ = false;
    if (!window_target_) return;
    const auto current = window_target_->GetPixelSize();
    if (current.width == width && current.height == height) return;
    if (FAILED(window_target_->Resize(D2D1::SizeU(width, height)))) release_target();
}

void Canvas::set_dpi(float dpi) {
    dpi_ = dpi;
    if (target_) target_->SetDpi(dpi, dpi);
    refresh_text_rendering();
}

void Canvas::refresh_text_rendering() {
    frame_valid_ = false;
    if (!target_ || !dwrite_) return;
    text_monitor_ = hwnd_ ? MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) : nullptr;
    rendering_params_.Reset();
    monitor_parameters_ = false;
    custom_parameters_ = false;
    ComPtr<IDWriteRenderingParams> defaults;
    if (text_monitor_ && SUCCEEDED(dwrite_->CreateMonitorRenderingParams(text_monitor_, defaults.GetAddressOf())) && defaults) {
        monitor_parameters_ = true;
    } else {
        defaults.Reset();
        dwrite_->CreateRenderingParams(defaults.GetAddressOf());
    }

    // Keep monitor tuning and automatic font-size rasterization. Subpixel text
    // is used only on an opaque RGB/BGR display when enabled in Windows.
    if (defaults) {
        custom_parameters_ = SUCCEEDED(dwrite_->CreateCustomRenderingParams(
            defaults->GetGamma(), defaults->GetEnhancedContrast(), defaults->GetClearTypeLevel(),
            defaults->GetPixelGeometry(), DWRITE_RENDERING_MODE_DEFAULT, rendering_params_.GetAddressOf())) &&
            rendering_params_;
        if (!custom_parameters_) {
            rendering_params_.Reset();
            // A null parameter set also restores DirectWrite's default selection.
        }
    }
    target_->SetTextRenderingParams(rendering_params_.Get());
    const auto format = target_->GetPixelFormat();
    const bool opaque = format.alphaMode == D2D1_ALPHA_MODE_IGNORE;
    const auto geometry = rendering_params_ ? rendering_params_->GetPixelGeometry() : DWRITE_PIXEL_GEOMETRY_FLAT;
    const float level = rendering_params_ ? rendering_params_->GetClearTypeLevel() : 0;
    target_->SetTextAntialiasMode(text_antialias_policy(read_system_text_smoothing(), opaque, geometry, level));
}

TextRenderingInfo Canvas::text_rendering_info() const {
    TextRenderingInfo info;
    info.font_family = family_;
    info.primary_font_has_cjk = primary_font_has_cjk_;
    info.dpi = dpi_;
    info.text_scale = text_scale_;
    if (!target_) return info;
    float dpi_y = 0.0f;
    target_->GetDpi(&info.dpi, &dpi_y);
    const auto format = target_->GetPixelFormat();
    info.target_opaque = format.format == DXGI_FORMAT_B8G8R8A8_UNORM && format.alphaMode == D2D1_ALPHA_MODE_IGNORE;
    const auto aa = target_->GetTextAntialiasMode();
    if (aa == D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE) info.antialias_mode = "cleartype";
    else if (aa == D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE) info.antialias_mode = "grayscale";
    else if (aa == D2D1_TEXT_ANTIALIAS_MODE_ALIASED) info.antialias_mode = "aliased";
    else info.antialias_mode = "default";
    ComPtr<IDWriteRenderingParams> actual;
    target_->GetTextRenderingParams(actual.GetAddressOf());
    info.follows_system_policy = aa == text_antialias_policy(read_system_text_smoothing(), info.target_opaque,
        actual ? actual->GetPixelGeometry() : DWRITE_PIXEL_GEOMETRY_FLAT, actual ? actual->GetClearTypeLevel() : 0);
    if (actual) {
        info.monitor_parameters = monitor_parameters_ && actual.Get() == rendering_params_.Get();
        info.custom_parameters = custom_parameters_ && actual.Get() == rendering_params_.Get();
        info.gamma = actual->GetGamma();
        info.enhanced_contrast = actual->GetEnhancedContrast();
        info.cleartype_level = actual->GetClearTypeLevel();
        switch (actual->GetRenderingMode()) {
            case DWRITE_RENDERING_MODE_DEFAULT: info.rendering_mode = "automatic"; break;
            case DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC: info.rendering_mode = "natural_symmetric"; break;
            case DWRITE_RENDERING_MODE_NATURAL: info.rendering_mode = "natural"; break;
            case DWRITE_RENDERING_MODE_ALIASED: info.rendering_mode = "aliased"; break;
            default: info.rendering_mode = "system"; break;
        }
        switch (actual->GetPixelGeometry()) {
            case DWRITE_PIXEL_GEOMETRY_RGB: info.pixel_geometry = "rgb"; break;
            case DWRITE_PIXEL_GEOMETRY_BGR: info.pixel_geometry = "bgr"; break;
            default: info.pixel_geometry = "flat"; break;
        }
    }
    return info;
}

void Canvas::set_text_scale(float scale) {
    if (scale != text_scale_) {
        frame_valid_ = false;
        text_scale_ = scale;
        reset_formats();
    }
}

void Canvas::reset_formats() { formats_.clear(); text_layout_cache_.clear(); widest_text_cache_.clear(); }

void Canvas::set_dirty_rect(RECT pixels, bool animation_damage) noexcept {
    limit_next_frame_ = !IsRectEmpty(&pixels) && (animation_damage || EqualRect(&pixels, &signal_bounds_)) && dpi_ > 0;
    if (!limit_next_frame_) return;
    const float scale = 96.0f / dpi_;
    damage_ = D2D1::RectF(pixels.left * scale, pixels.top * scale, pixels.right * scale, pixels.bottom * scale);
}

bool Canvas::begin(float content_opacity) {
    if ((!target_ || !brush_) && (!hwnd_ || !attach(hwnd_, dpi_))) return false;
    // Same-DPI monitor moves do not necessarily produce WM_DPICHANGED.
    if (hwnd_ && MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) != text_monitor_) refresh_text_rendering();
    target_->BeginDraw();
    app_icon_painted_ = false;
    content_opacity_ = std::clamp(content_opacity, 0.f, 1.f);
    reveal_frame_ = content_opacity_ < 1;
    target_->SetTransform(D2D1::Matrix3x2F::Identity());
    partial_frame_ = std::exchange(limit_next_frame_, false) && frame_valid_ && retained_ && !reveal_frame_;
    if (partial_frame_) target_->PushAxisAlignedClip(damage_, D2D1_ANTIALIAS_MODE_ALIASED);
    scroll_ = 0;
    return true;
}

bool Canvas::end() {
    if (std::exchange(fading_content_, false)) target_->PopLayer();
    if (partial_frame_) target_->PopAxisAlignedClip();
    const HRESULT hr = target_->EndDraw();
    frame_valid_ = SUCCEEDED(hr) && !reveal_frame_;
    if (hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        release_target();
        return false;
    }
    return SUCCEEDED(hr);
}

void Canvas::clear(const D2D1_COLOR_F& color, bool glass_cards) {
    if (std::exchange(glass_cards_, glass_cards) != glass_cards) kit_.reset();
    target_->Clear(color);
    if (!reveal_frame_ || color.a >= 1 || fading_content_) return;
    if (!content_layer_ && FAILED(target_->CreateLayer(nullptr, content_layer_.GetAddressOf()))) return;
    auto layer = D2D1::LayerParameters();
    layer.opacity = content_opacity_;
    target_->PushLayer(layer, content_layer_.Get());
    fading_content_ = true;
}

void Canvas::reveal(const D2D1_COLOR_F& background, float alpha) {
    if (background.a < 1 || !(alpha >= 0 && alpha < 1) || partial_frame_) return;
    // Keep the HWND and its hit regions fixed. A dimmed frame must never
    // become the retained background for a later signal-only update.
    reveal_frame_ = true;
    set_scroll(0);
    const auto size = target_->GetSize();
    auto shade = background;
    shade.a = 1 - alpha;
    fill_rect(D2D1::RectF(0, 0, size.width, size.height), shade);
}

bool Canvas::tick_motion(HWND hwnd, bool& covered) {
    covered = false;
    if (!signal_motion_.active()) return false;
    if (!hwnd || !IsWindowVisible(hwnd) || IsIconic(hwnd) || IsRectEmpty(&signal_bounds_)) {
        signal_motion_.stop();
        return false;
    }
    if (occluded()) {
        covered = true;
        signal_motion_.suspend();
        return false;
    }
    if (limit_motion()) {
        signal_motion_.stop();
        InvalidateRect(hwnd, &signal_bounds_, FALSE);
        return false;
    }
    if (signal_motion_.step(motion_clock())) InvalidateRect(hwnd, &signal_bounds_, FALSE);
    return signal_motion_.active();
}

bool Canvas::signal_pointer(SignalPointer phase, float local_x, float local_y) {
    if (!signal_motion_.pointer(phase, local_x, local_y)) return false;
    pointer_dirty_ = true;
    return true;
}

void Canvas::signal(const motion::LineInput& input, const D2D1_RECT_F& rect, const Palette& palette) {
    if (defer_signal_) return;
    D2D1_MATRIX_3X2_F previous{};
    target_->GetTransform(&previous);
    target_->SetTransform(D2D1::Matrix3x2F::Translation(rect.left, rect.top) * previous);
    target_->PushAxisAlignedClip(D2D1::RectF(0, 0, rect.right - rect.left, 60), D2D1_ANTIALIAS_MODE_ALIASED);
    signal_motion_.draw(kit(palette), input);
    target_->PopAxisAlignedClip();
    target_->SetTransform(previous);
}

void Canvas::app_icon(const D2D1_RECT_F& rect) {
    auto& icon = rect.right - rect.left <= 24 ? caption_icon_ : brand_icon_;
    if (target_ && icon.draw(target_.Get(), rect, dpi_)) app_icon_painted_ = true;
}

void Canvas::fill_round(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color) {
    brush_->SetColor(faded(color));
    if (radius <= 0) target_->FillRectangle(rect, brush_.Get());
    else target_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), brush_.Get());
}

void Canvas::stroke_round(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width) {
    brush_->SetColor(faded(color));
    const float inset = width / 2;
    const D2D1_RECT_F r = D2D1::RectF(rect.left + inset, rect.top + inset, rect.right - inset, rect.bottom - inset);
    if (radius <= 0) target_->DrawRectangle(r, brush_.Get(), width);
    else target_->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush_.Get(), width);
}

void Canvas::flyout_rim(const Palette& palette, float width, float height, float opacity) {
    if (width < 2 || height < 2 || opacity <= 0) return;
    set_zoom(1, {});
    set_scroll(0);
    auto color = palette.high_contrast ? palette.text_primary : palette.role("panelRim");
    color.a *= opacity;
    const float corner = std::min({design::size::panel_radius, width * .5f, height * .5f});
    stroke_round({0, 0, width, height}, palette.high_contrast ? 0.f : corner - .5f, color, 1.f);
}

void Canvas::fill_rect(const D2D1_RECT_F& rect, const D2D1_COLOR_F& color) {
    brush_->SetColor(faded(color));
    target_->FillRectangle(rect, brush_.Get());
}

void Canvas::line(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& color, float width) {
    brush_->SetColor(faded(color));
    target_->DrawLine(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), brush_.Get(), width, round_stroke_.Get());
}

float Canvas::line_height(TextStyle style) const {
    return font_metrics(style).line_height;
}

FontMetricsInfo Canvas::font_metrics(TextStyle style) const {
    const auto spec = font_spec(style, compact_type_);
    FontMetricsInfo info;
    info.size = spec.size * text_scale_;
    info.line_height = info.size * (spec.heading ? tokens::kFontHeadingLineHeight : tokens::kFontLineHeight);
    info.actual_weight = spec.weight;
    const auto face = font_metrics_.find({spec.mono ? std::wstring(L"Consolas") : family_, spec.weight});
    if (face != font_metrics_.end()) {
        const auto& metrics = face->second.metrics;
        const float scale = info.size / metrics.designUnitsPerEm;
        info.ascent = metrics.ascent * scale;
        info.descent = metrics.descent * scale;
        info.line_height = std::max(info.line_height, info.ascent + info.descent);
        info.baseline = info.ascent + (info.line_height - info.ascent - info.descent) / 2;
        info.actual_weight = face->second.weight;
        info.face_metrics = true;
    } else {
        info.baseline = info.line_height * 0.8f;
        info.ascent = info.baseline;
        info.descent = info.line_height - info.baseline;
    }
    return info;
}

IDWriteTextFormat* Canvas::format(TextStyle style) {
    auto found = formats_.find(style);
    if (found != formats_.end()) return found->second.Get();
    const auto spec = font_spec(style, compact_type_);
    const auto metrics = font_metrics(style);
    const wchar_t* family = spec.mono ? L"Consolas" : family_.c_str();
    ComPtr<IDWriteTextFormat> fmt;
    if (FAILED(dwrite_->CreateTextFormat(family, nullptr, static_cast<DWRITE_FONT_WEIGHT>(spec.weight), DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, metrics.size, L"zh-CN", fmt.GetAddressOf())))
        return nullptr;
    fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    fmt->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, metrics.line_height, metrics.baseline);
    formats_[style] = fmt;
    return fmt.Get();
}

D2D1_SIZE_F Canvas::measure(std::wstring_view text, TextStyle style, float max_width) {
    IDWriteTextFormat* fmt = format(style);
    if (!fmt || text.empty()) return D2D1::SizeF(0, text.empty() ? 0 : line_height(style));
    const auto result = text_layout_cache_.get(dwrite_.Get(), fmt, text, max_width);
    if (!result.layout)
        return D2D1::SizeF(max_width, line_height(style));
    return D2D1::SizeF(result.facts.width, result.facts.height);
}

std::wstring Canvas::widest_text(TextStyle style, std::initializer_list<std::wstring> candidates) {
    if (candidates.size() == 0) return {};
    for (const auto& entry : widest_text_cache_) {
        if (entry.style == style && entry.candidates.size() == candidates.size() &&
            std::equal(entry.candidates.begin(), entry.candidates.end(), candidates.begin())) return entry.widest;
    }
#ifdef SZU_VIEW_TESTING
    ++widest_text_calculations_;
#endif
    std::wstring widest;
    float widest_width = 0;
    std::size_t character_count = 0;
    for (const auto& candidate : candidates) {
        const float width = measure(candidate, style, 10000).width;
        if (width > widest_width) { widest_width = width; widest = candidate; }
        character_count += candidate.size();
    }
    // Fixed label sets get their own small cache instead of displacing page layouts.
    // Larger or dynamic input remains measurable without retaining unbounded text.
    if (candidates.size() <= 32 && character_count <= 4096) {
        if (widest_text_cache_.size() == 16) widest_text_cache_.erase(widest_text_cache_.begin());
        widest_text_cache_.push_back({style, {candidates.begin(), candidates.end()}, widest});
    }
    return widest;
}

#ifdef SZU_VIEW_TESTING
TextLayoutFacts Canvas::inspect_text_layout_for_testing(std::wstring_view text, TextStyle style, float max_width) {
    return text_layout_cache_.get(dwrite_.Get(), format(style), text, max_width).facts;
}
#endif

void Canvas::text(std::wstring_view text, TextStyle style, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color, bool center,
                  bool underline) {
    IDWriteTextFormat* fmt = format(style);
    if (!fmt || text.empty()) return;
    const float width = rect.right - rect.left > 1 ? rect.right - rect.left : 1;
    const auto result = text_layout_cache_.get(dwrite_.Get(), fmt, text, width);
    const auto& layout = result.layout;
    if (!layout) return;
#ifdef SZU_VIEW_TESTING
    ++drawn_text_layouts_;
#endif
    layout->SetTextAlignment(center ? DWRITE_TEXT_ALIGNMENT_CENTER : DWRITE_TEXT_ALIGNMENT_LEADING);
    layout->SetUnderline(underline, DWRITE_TEXT_RANGE{0, static_cast<UINT32>(text.size())});
    brush_->SetColor(faded(color));
    const float left = rect.left + (center ? std::max(0.0f, (width - result.facts.layout_width) / 2) : 0.0f);
    target_->DrawTextLayout(D2D1::Point2F(left, rect.top), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void Canvas::text_single_line(std::wstring_view text, TextStyle style, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color) {
    IDWriteTextFormat* fmt = format(style);
    const float width = rect.right - rect.left, height = rect.bottom - rect.top;
    if (!fmt || text.empty() || width <= 0 || height <= 0) return;
    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(dwrite_->CreateTextLayout(text.data(), static_cast<UINT32>(text.size()), fmt, width, height, layout.GetAddressOf())))
        return;
#ifdef SZU_VIEW_TESTING
    ++drawn_text_layouts_;
#endif
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(dwrite_->CreateEllipsisTrimmingSign(fmt, ellipsis.GetAddressOf()))) {
        const DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        layout->SetTrimming(&trimming, ellipsis.Get());
    }
    brush_->SetColor(faded(color));
    target_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_ALIASED);
    target_->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    target_->PopAxisAlignedClip();
}

ID2D1PathGeometry* Canvas::geometry(std::string_view name) {
    auto found = icons_.find(name);
    if (found != icons_.end()) return found->second.Get();
    const std::string_view data = icons::path(name);
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (data.empty() || FAILED(d2d_->CreatePathGeometry(geo.GetAddressOf())) || FAILED(geo->Open(sink.GetAddressOf()))) return nullptr;
    const std::string copy(data);
    const char* p = copy.c_str();
    bool open = false;
    auto number = [&p]() {
        while (*p == ' ' || *p == ',') ++p;
        char* end = nullptr;
        const float v = std::strtof(p, &end);
        p = end;
        return v;
    };
    while (*p) {
        while (*p == ' ') ++p;
        const char command = *p;
        if (!command) break;
        ++p;
        if (command == 'M') {
            if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
            const float x = number(), y = number();
            sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_HOLLOW);
            open = true;
        } else if (command == 'L') {
            const float x = number(), y = number();
            sink->AddLine(D2D1::Point2F(x, y));
        } else if (command == 'C') {
            const float x1 = number(), y1 = number(), x2 = number(), y2 = number(), x = number(), y = number();
            sink->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x, y)));
        } else if (command == 'Z') {
            if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            open = false;
        } else {
            break;  // generator guarantees M/L/C/Z only
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    icons_.emplace(std::string(name), geo);
    return geo.Get();
}

void Canvas::icon(std::string_view name, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color, float rotation_degrees) {
    if (name.starts_with("tray.")) {
        motion::Drawing drawing;
        TrayGlyphs::draw_sample(name.substr(5), drawing);
        const float scale = (rect.right - rect.left) / float(design::TrayMark::box);
        D2D1_MATRIX_3X2_F previous;
        target_->GetTransform(&previous);
        target_->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
            D2D1::Matrix3x2F::Translation(rect.left, rect.top) * previous);
        render_motion(d2d_.Get(), target_.Get(), brush_.Get(), round_stroke_.Get(), nullptr,
                      drawing, SignalColors{faded(color)});
        target_->SetTransform(previous);
        return;
    }
    ID2D1PathGeometry* geo = geometry(name);
    if (!geo) return;
    const float size = rect.right - rect.left;
    const float scale = size / 24.0f;
    D2D1_MATRIX_3X2_F previous;
    target_->GetTransform(&previous);
    D2D1_MATRIX_3X2_F local = D2D1::Matrix3x2F::Scale(D2D1::SizeF(scale, scale)) * D2D1::Matrix3x2F::Translation(rect.left, rect.top);
    if (rotation_degrees != 0)
        local = local * D2D1::Matrix3x2F::Rotation(rotation_degrees, D2D1::Point2F(rect.left + size / 2, rect.top + size / 2));
    target_->SetTransform(local * previous);
    brush_->SetColor(faded(color));
    target_->DrawGeometry(geo, brush_.Get(), 1.75f, round_stroke_.Get());
    target_->SetTransform(previous);
}

void Canvas::push_clip(const D2D1_RECT_F& rect) { target_->PushAxisAlignedClip(rect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE); }
void Canvas::pop_clip() { target_->PopAxisAlignedClip(); }

void Canvas::set_scroll(float dy) {
    scroll_ = dy;
    auto place = D2D1::Matrix3x2F::Translation(0, -dy);
    if (zoom_ != 1) place = place * D2D1::Matrix3x2F::Scale(zoom_, zoom_, zoom_center_);
    target_->SetTransform(place);
}

}  // namespace szu::app
