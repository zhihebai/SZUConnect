// Draws the compiled application icon without duplicating its raster resource.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <d2d1.h>
#include <wrl/client.h>
#include <array>
#include <memory>
#include <string_view>
#include "panel_motion.hpp"
#include "szu_motion.hpp"

namespace szu::app {

class BrandIcon {
public:
    // Call on the COM-initialized UI thread, between BeginDraw and EndDraw.
    // A true result means the draw was queued; EndDraw reports device errors.
    bool draw(ID2D1RenderTarget* target, const D2D1_RECT_F& rect, float dpi);
    void reset();

private:
    Microsoft::WRL::ComPtr<ID2D1RenderTarget> target_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
    float dpi_ = 0.0f;
    int pixel_size_ = 0;
};

class TrayGlyphs {
public:
    TrayGlyphs();
    TrayGlyphs(const TrayGlyphs&) = delete;
    TrayGlyphs& operator=(const TrayGlyphs&) = delete;
    ~TrayGlyphs();

    // The shell copies the icon synchronously. Do not destroy the returned handle.
    HICON get(std::string_view state, bool dark, int pixel_size, bool animate, double now,
              double collapse = 0, UINT edge = ABE_BOTTOM);
    UINT interval_ms() const noexcept { return running_ ? motion::frame_interval_ms : 0; }
    void clear() noexcept;
    static design::TrayMark for_state(std::string_view state) noexcept;
    static void draw_sample(std::string_view state, motion::Drawing& drawing);
    design::TrayMark mark() const noexcept { return mark_; }
    bool ready() const noexcept { return ready_; }

private:
    struct Renderer;
    std::unique_ptr<Renderer> renderer_;
    design::TrayMark mark_{design::Mark::idle};
    bool running_ = false, ready_ = false;
    static constexpr unsigned wave_start = 4;
    static constexpr unsigned chevron = wave_start + motion::Wave::half_cycle + 1;
    std::array<HICON, chevron + 1> icons_{};
    unsigned chevron_alpha_ = 0;
    UINT chevron_edge_ = ABE_BOTTOM;
    double wave_time_ = 0, last_tick_ = 0;
    int size_ = 0;
    bool dark_ = false;
};

}  // namespace szu::app
