#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include "szu_frame_clock.hpp"
#include "tray_transition.hpp"

namespace szu::app {

class CompactWindow {
public:
    // WS_OVERLAPPED implicitly adds a caption. Only the client draws title buttons.
    static constexpr DWORD host_style = WS_POPUP | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX |
                                        WS_MAXIMIZEBOX | WS_CLIPCHILDREN;
    static LRESULT calculate_client(HWND window, WPARAM extended, LPARAM data);
    static constexpr UINT_PTR animation_timer = 0x5311;
    static constexpr UINT_PTR dismissal_timer = 0x5312;
    static constexpr int width = static_cast<int>(design::size::panel_width), height = 168, min_height = 164;
    static constexpr int inset = static_cast<int>(design::size::panel_gap);
    static constexpr int expanded_width = static_cast<int>(design::size::wide_width);
    static constexpr int split_width = static_cast<int>(design::size::split_width);
    static constexpr int list_height = static_cast<int>(design::size::history_max);
    static constexpr int list_toolbar = static_cast<int>(design::size::strip_height);
    static constexpr int utility_width = design::size::settings_width, utility_height = design::size::settings_height;
    static constexpr int utility_limit = design::size::tool_limit;
    static constexpr UINT frame_message = WM_APP + 40;
    static constexpr UINT edits_message = WM_APP + 41;   // 换页滑完，把输入框放回来
    enum class Track : unsigned { window = 1, popup = 2, signal = 4, controls = 8 };
    bool start_track(HWND window, Track track);
    void stop_track(Track track);
    bool take_frame(WPARAM ticket) { return clock_.accept(ticket); }
    bool tracking(Track track) const { return (tracks_ & static_cast<unsigned>(track)) != 0; }
    int panel_width() const { return panel_width_; }
    void set_text_scale(float scale);

    static RECT fit(RECT frame, RECT work, LONG margin) noexcept;
    static RECT place(POINT anchor, SIZE size, RECT work, LONG margin, UINT dpi = 96) noexcept;
    static POINT dragged_origin(const motion::PanelPull& pull, POINT pointer, UINT dpi) noexcept;
    static RECT dragged_frame(const motion::PanelPull& pull, POINT pointer, UINT dpi, SIZE client_dip,
                              RECT borders, RECT work) noexcept;
    static SIZE outer_size(HWND window, UINT dpi, int client_width, int client_height);
    static bool same_app(HWND target);
    static bool has_visible_owner_popup(HWND window);

    void anchor(POINT point, SIZE icon_size = {});
    void reanchor(POINT point, SIZE icon_size = {});
    std::optional<motion::TrayLayout> tray_layout(HWND window) const;
    void reset(HWND window);
    void prepare(HWND window, bool attached, bool utility);
    void fit_content(HWND window, bool attached, bool expanded, int measured, bool animate);
    struct PageLayout {
        int guide_step, tab;
        bool account_editor, expanded_networks;
        float text_scale;
        bool operator==(const PageLayout&) const = default;
    };
    float fit_page(HWND window, PageLayout page, int measured, bool typing, bool animate);
    void toggle_width(HWND window, bool expand);
    void resize_started(HWND window);
    void resize_ended(HWND window, bool expanded);
    bool placing() const { return placing_; }
    bool dragging() const { return pull_.has_value(); }
    void begin_pull(HWND window, POINT point, int detached_height);
    struct Detach {
        RECT frame;
        SIZE client;
    };
    bool move_pull(HWND window, POINT point, bool detached, bool& refit, const Detach* first);
    std::optional<Detach> detach_client(HWND window, POINT point) const;
    void end_pull(HWND window, bool detached);
    bool begin_reveal(HWND window, bool attached, bool allowed, bool tool = false);
    void finish_reveal(HWND window);
    void tool_presented();
    bool begin_tool_exit(HWND window);
    void reverse_tool_exit();
    bool exiting_tool() const noexcept { return tool_exit_; }
    bool revealing_tool() const noexcept { return tool_exit_ || tool_alpha_ < 1; }
    static float tool_opacity(double elapsed) noexcept;
    float tool_scale() const noexcept { return .97f + .03f * tool_alpha_; }
    float alpha() const noexcept { return revealing_tool() ? tool_alpha_ : 0.72f + 0.28f * static_cast<float>(motion_.alpha()); }
    bool resizing() const noexcept { return motion_.resizing(); }
    void stop_animation(HWND window);
    bool animate(HWND window);
    bool animating() const { return animating_; }

private:
    void resize_to(HWND window, RECT frame, RECT next, bool attached, bool animate, double duration);
    void position(HWND window, RECT frame, bool style_changed = false, bool first_resize = false);
    static bool set_attached_style(HWND window, bool attached);
    std::optional<POINT> anchor_;
    SIZE icon_size_{};
    bool reanchoring_ = false;
    struct SavedFrame { RECT frame; HMONITOR monitor; UINT dpi; };
    std::optional<SavedFrame> previous_;
    std::optional<PageLayout> fitted_page_;
    int page_height_ = 0;
    std::optional<motion::PanelPull> pull_;
    RECT pull_work_{};
    int pull_height_ = 0;
    std::optional<int> list_height_override_;
    double pull_scale_ = 1;
    bool fresh_ = false, placing_ = false, sizing_ = false;
    int initial_height_ = 0;
    motion::WindowMotion motion_;
    std::optional<double> tool_start_;
    float tool_alpha_ = 1;
    double tool_time_ = 0;
    bool tool_exit_ = false;
    double frame_time_ = 0;
    bool animating_ = false;
    int panel_width_ = width;
    unsigned tracks_ = 0;
    design::FrameClock clock_;
};

}  // namespace szu::app
