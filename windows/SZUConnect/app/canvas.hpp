// Direct2D / DirectWrite drawing surface in device-independent pixels (DIPs).
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wrl/client.h>
#include <wincodec.h>

#include <initializer_list>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include "brand_icon.hpp"
#include "compact_motion.hpp"
#include "text_layout.hpp"

namespace szu::design { class Kit; }

namespace szu::app {

class Scene;
struct Palette;

enum class TextStyle { hero, title, headline, body, body_strong, callout, callout_strong, caption, caption_strong, mono, panel_title };

struct TextRenderingInfo {
    std::string antialias_mode = "unavailable";
    std::string rendering_mode = "unavailable";
    std::string pixel_geometry = "unavailable";
    std::wstring font_family;
    float dpi = 96.0f;
    float text_scale = 1.0f;
    float gamma = 0.0f;
    float enhanced_contrast = 0.0f;
    float cleartype_level = 0.0f;
    bool target_opaque = false;
    bool monitor_parameters = false;
    bool custom_parameters = false;
    bool primary_font_has_cjk = false;
    bool follows_system_policy = false;
};

struct FontMetricsInfo {
    float size = 0;
    float line_height = 0;
    float baseline = 0;
    float ascent = 0;
    float descent = 0;
    int actual_weight = 0;
    bool face_metrics = false;
};

class Canvas {
public:
    Canvas();
    ~Canvas();
    design::Kit& kit(const Palette& palette);   // Windows 11 控件画法。随渲染目标、主题和文字缩放重建
    bool init(const Canvas* source = nullptr);
    ID2D1Factory* drawing_factory() const { return d2d_.Get(); }
    IDWriteFactory* text_factory() const { return dwrite_.Get(); }
    bool attach(HWND hwnd, float dpi);  // (re)creates the HWND render target
    void resize(UINT width, UINT height);
    void set_dpi(float dpi);
    void set_text_scale(float scale);
    void set_compact_type(bool compact) {
        if (compact_type_ == compact) return;
        compact_type_ = compact;
        reset_formats();
    }
    void refresh_text_rendering();       // refresh after display or system text settings change
    TextRenderingInfo text_rendering_info() const;
    bool begin(float content_opacity = 1);
    bool end();                         // false: device lost, target recreated on next begin

    void clear(const D2D1_COLOR_F& color, bool glass_cards = false);
    void reveal(const D2D1_COLOR_F& background, float alpha);
    void fill_round(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color);
    void stroke_round(const D2D1_RECT_F& rect, float radius, const D2D1_COLOR_F& color, float width);
    void flyout_rim(const Palette& palette, float width, float height, float opacity = 1.f);
    void fill_rect(const D2D1_RECT_F& rect, const D2D1_COLOR_F& color);
    void line(float x1, float y1, float x2, float y2, const D2D1_COLOR_F& color, float width);
    void text(std::wstring_view text, TextStyle style, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color,
              bool center = false, bool underline = false);
    // A bounded single line: overflow gets an ellipsis, never another line.
    void text_single_line(std::wstring_view text, TextStyle style, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color);
    D2D1_SIZE_F measure(std::wstring_view text, TextStyle style, float max_width);
    std::wstring widest_text(TextStyle style, std::initializer_list<std::wstring> candidates);
    void icon(std::string_view name, const D2D1_RECT_F& rect, const D2D1_COLOR_F& color, float rotation_degrees = 0);
    void app_icon(const D2D1_RECT_F& rect);
    UINT update_motion(const Scene& scene, bool visible, bool reduced);
    bool tick_motion(HWND hwnd, bool& covered);
    bool signal_pointer(SignalPointer phase, float local_x, float local_y);
    void signal(const motion::LineInput& input, const D2D1_RECT_F& rect, const Palette& palette);
    void set_dirty_rect(RECT pixels, bool animation_damage = false) noexcept;
    bool occluded() const noexcept {
        return window_target_ && (window_target_->CheckWindowState() & D2D1_WINDOW_STATE_OCCLUDED);
    }
    bool partial_frame() const noexcept { return partial_frame_; }
    bool outside_damage(const D2D1_RECT_F& rect) const noexcept {
        return partial_frame_ && (rect.bottom < damage_.top || rect.top > damage_.bottom);
    }
    bool app_icon_painted() const { return app_icon_painted_; }
    void set_zoom(float scale, D2D1_POINT_2F center) noexcept { zoom_ = scale; zoom_center_ = center; }   // 对话框弹出时从略大缩到原大；下一次 set_scroll 起生效
    void set_opacity(float alpha) noexcept { opacity_ = alpha; }   // 之后画的内容整体变淡，用于淡入和换页
    void push_clip(const D2D1_RECT_F& rect);
    void pop_clip();
    void set_scroll(float dy);          // translation applied to subsequent drawing
    float dpi() const { return dpi_; }
    float line_height(TextStyle style) const;
    FontMetricsInfo font_metrics(TextStyle style) const;
    bool attach_bitmap(HWND hwnd, float dpi, IWICBitmap* bitmap);
    void defer_signal(bool active) noexcept { defer_signal_ = active; }
    bool use_backdrop(bool enable);
    bool has_backdrop() const noexcept { return translucent_; }
#ifdef SZU_VIEW_TESTING
    std::size_t drawn_text_layouts_for_testing() const { return drawn_text_layouts_; }
    void reset_drawn_text_layouts_for_testing() { drawn_text_layouts_ = 0; }
    TextLayoutFacts inspect_text_layout_for_testing(std::wstring_view text, TextStyle style, float max_width);
    IDWriteTextFormat* text_format_for_testing(TextStyle style) { return format(style); }
    std::size_t widest_text_calculations_for_testing() const { return widest_text_calculations_; }
    std::size_t widest_text_cache_size_for_testing() const { return widest_text_cache_.size(); }
#endif

private:
    float opacity_ = 1, zoom_ = 1;
    D2D1_POINT_2F zoom_center_{};
    D2D1_COLOR_F faded(D2D1_COLOR_F color) const noexcept { color.a *= opacity_; return color; }
    void release_target();
    std::unique_ptr<design::Kit> kit_;
    bool kit_dark_ = false, kit_contrast_ = false, kit_glass_ = false, glass_cards_ = false;
    float kit_scale_ = 0;
    bool prepare_target();
    IDWriteTextFormat* format(TextStyle style);
    ID2D1PathGeometry* geometry(std::string_view name);
    void reset_formats();
    bool compact_type_ = false;

    Microsoft::WRL::ComPtr<ID2D1Factory> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    Microsoft::WRL::ComPtr<ID2D1HwndRenderTarget> window_target_;
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> round_stroke_;
    Microsoft::WRL::ComPtr<ID2D1StrokeStyle> dot_stroke_;
    Microsoft::WRL::ComPtr<IDWriteRenderingParams> rendering_params_;
    std::map<TextStyle, Microsoft::WRL::ComPtr<IDWriteTextFormat>> formats_;
    TextLayoutCache text_layout_cache_;
    struct WidestTextCacheEntry {
        TextStyle style;
        std::vector<std::wstring> candidates;
        std::wstring widest;
    };
    std::vector<WidestTextCacheEntry> widest_text_cache_;
    struct FontFaceMetrics { DWRITE_FONT_METRICS metrics{}; int weight = 0; };
    std::map<std::pair<std::wstring, int>, FontFaceMetrics> font_metrics_;
    std::map<std::string, Microsoft::WRL::ComPtr<ID2D1PathGeometry>, std::less<>> icons_;
    std::wstring family_;
    HWND hwnd_ = nullptr;
    HMONITOR text_monitor_ = nullptr;
    bool monitor_parameters_ = false;
    bool custom_parameters_ = false;
    bool primary_font_has_cjk_ = false;
    bool app_icon_painted_ = false;
    BrandIcon brand_icon_, caption_icon_;
    SignalMotion signal_motion_;
    bool translucent_ = false, defer_signal_ = false;
    bool pointer_dirty_ = false;
    RECT signal_bounds_{};
    D2D1_RECT_F damage_{};
    bool retained_ = false, frame_valid_ = false, partial_frame_ = false, limit_next_frame_ = false;
    bool reveal_frame_ = false, fading_content_ = false;
    float content_opacity_ = 1;
    Microsoft::WRL::ComPtr<ID2D1Layer> content_layer_;
    float dpi_ = 96.0f;
    float text_scale_ = 1.0f;
    float scroll_ = 0.0f;
#ifdef SZU_VIEW_TESTING
    std::size_t drawn_text_layouts_ = 0;
    std::size_t widest_text_calculations_ = 0;
#endif
};

}  // namespace szu::app
