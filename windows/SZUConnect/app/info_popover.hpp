// Small owned explanation window. It never disables or dims its owner.
#pragma once
#include "accessibility.hpp"
#include "callout_motion.hpp"
#include "info_popover_placement.hpp"

namespace szu::app {
class InfoPopover final : public AccessHost {
public:
    explicit InfoPopover(HWND owner);
    ~InfoPopover() override;
    bool show(std::wstring title, std::wstring body, RECT anchor, RECT context,
              const Palette& palette, float dpi, float text_scale, bool keyboard, bool acrylic = false);
    // User dismissal may finish painting after input and automation have gone.
    void dismiss(bool restore_focus = false);
    // Owner teardown, invalid anchors and deactivation must not leave a tail.
    void hide(bool restore_focus = false);
    bool visible() const { return !closing_ && hwnd_ && IsWindowVisible(hwnd_); }
    HWND host_window() const override { return hwnd_; }
    std::wstring host_automation_id() const override { return L"SZUConnect.InfoPopover"; }
    const Scene& host_scene() const override;
    float host_scale() const override { return dpi_ / 96.0f; }
    std::string host_focus() const override;
    bool host_interactive() const override { return visible() && IsWindowEnabled(hwnd_); }
    void host_set_focus(const std::string& id) override;
    void host_activate(const std::string& id) override;
    void focus_close();
    bool scroll(float dy);
#ifdef SZU_VIEW_TESTING
    bool layout_for_testing(const std::wstring& title, const std::wstring& body, float dpi, float width, float height) {
        if (hwnd_ || !canvas_.init()) return false;
        title_ = title;
        body_ = body;
        dpi_ = dpi;
        canvas_.set_dpi(dpi);
        canvas_.set_compact_type(true);
        layout(width, height > 0 ? height : natural_height(width));
        return true;
    }
    float height_for_testing() const { return height_; }
    bool moving_for_testing() const { return motion_.running(); }
    float progress_for_testing() const { return motion_.progress(); }
    bool closing_for_testing() const { return closing_; }
    bool occluded_for_testing() const { return canvas_.occluded(); }
    void paint_for_testing(Canvas& canvas) { paint_content(canvas); }
    bool untinted_for_testing() const { return untinted_; }
    bool acrylic_for_testing() const { return canvas_.has_backdrop(); }
    unsigned frames_for_testing() const { return frames_; }
    IRawElementProviderFragment* close_for_testing() { return access_->retained_node_for_smoke("info.close"); }
#endif
private:
    static LRESULT CALLBACK window_proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    bool create();
    void paint_content(Canvas& canvas);
    void reset_actions();
    void return_focus(HWND foreground);
    float natural_height(float width);
#ifdef SZU_VIEW_TESTING
    unsigned frames_ = 0;
#endif
    void layout(float width, float height);
    HWND owner_, hwnd_ = nullptr;
    Canvas canvas_;
    Scene scene_;
    Interaction interaction_;
    Palette palette_ = make_palette(false, false);
    std::unique_ptr<Accessibility> access_;
    std::wstring title_, body_;
    float dpi_ = 96, text_scale_ = 1, width_ = 0, height_ = 0;
    bool tracking_ = false, acrylic_requested_ = false, untinted_ = false;
    CalloutMotion motion_;
    bool closing_ = false;
    RECT anchor_{};
    D2D1_POINT_2F pivot_{};
    UINT_PTR revision_ = 0;
};
} // namespace szu::app
