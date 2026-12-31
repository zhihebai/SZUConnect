#pragma once

#include "compact_motion.hpp"
#include "tray_transition.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>
#ifdef SZU_VIEW_TESTING
#include <wincodec.h>
#endif

namespace szu::app {
class Canvas;
class Scene;
struct Palette;
struct Interaction;

// Owns only app-drawn pixels for the current transition. The real panel remains
// the sole keyboard, accessibility, layout and input owner.
class TrayPopup {
public:
    static constexpr UINT_PTR timer = 0x5313;
    TrayPopup();
    ~TrayPopup();
    TrayPopup(const TrayPopup&) = delete;
    TrayPopup& operator=(const TrayPopup&) = delete;

    bool needs_warm_up() const { return !surface_ && (!initialized_ || !standby_); }
    void warm_up(HWND host, const Canvas& resources, const Palette& palette);
    bool prepare(HWND host, motion::TrayLayout layout, const Scene& scene, const Palette& palette,
                 design::TrayMark mark, bool taskbar_dark, float dpi, float text_scale, float spin, bool acrylic = false,
                 const Canvas* resources = nullptr, bool defer_content = false);
    bool needs_content() const;
    bool prepare_content(const Scene& scene, const Palette& palette, float dpi, float scale, float spin, const Canvas& resources);
    // Populated only by isolated host tests, once per direction of travel.
    struct FlightTiming {
        struct First {
            double surface{}, mask{}, drawn{}, uploaded{}, visible{};
        } first{};
        struct Handoff {
            double start{}, shadow{}, unmasked{}, synced{}, painted{};
            bool flush{};
        } handoff{};
        double glyph_release{};
        unsigned frames{}, reused{};
    };
    bool show_frame(motion::TrayProgress progress, bool opening,
                    std::optional<motion::TrayProgress> backdrop = {}, FlightTiming* trace = nullptr);
    bool covered() const;
    bool handed_off() const;
    void native_painted();
    BYTE layer_alpha() const;
    bool motion_glass_visible() const;
    static bool place_cover_for_smoke(HWND host, HWND cover, const TrayPopup* reversing);
    const char* cover_error_for_smoke(HWND cover) const;
    bool read_smoke_frame(HWND host, UINT& width, UINT& height, std::vector<std::uint8_t>& pixels) const;
    std::optional<D2D1_POINT_2F> project_hit(POINT client, motion::TrayProgress progress) const;
    bool matches(HWND host, const motion::TrayLayout& layout, const Scene& scene) const;
    bool refresh(HWND host, const motion::TrayLayout& layout, const Scene& scene, const Palette& palette,
                 bool taskbar_dark, float dpi, float text_scale, float spin, motion::TrayProgress progress,
                 const Canvas* resources = nullptr);
    bool align_opening();
    void reveal();
    void reset();
    bool ready() const { return surface_ != nullptr; }
    UINT edge() const;
#ifdef SZU_VIEW_TESTING
    bool frame_for_testing(motion::TrayProgress progress, IWICImagingFactory* imaging, IWICBitmap** image);
    bool has_relay_for_testing() const;
    design::FlightFrame flight_for_testing(motion::TrayProgress progress) const;
    motion::Point origin_for_testing() const;
#endif
private:
    struct Surface;
    bool matches_layout(HWND host, const motion::TrayLayout& layout) const;
    std::unique_ptr<Surface> surface_;
    HWND standby_ = nullptr, standby_glass_ = nullptr;
    bool initialized_ = false;
};
}  // namespace szu::app
