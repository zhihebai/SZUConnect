#pragma once
#include "accessibility.hpp"
#include "callout_motion.hpp"
#include "views.hpp"

namespace szu::app {

class TutorialNote final : public AccessHost {
public:
    explicit TutorialNote(ViewContext& ctx) : ctx_(ctx) {}
    ~TutorialNote() override;
    bool show(RECT anchor, const Palette& palette, float dpi, float text_scale, bool move_only, bool glass);
    void hide();
    void focus_next();
    HWND host_window() const override { return hwnd_; }
    std::wstring host_automation_id() const override { return L"SZUConnect.Tutorial"; }
    const Scene& host_scene() const override { return scene_; }
    float host_scale() const override { return dpi_ / 96.f; }
    std::string host_focus() const override;
    bool host_interactive() const override;
    void host_set_focus(const std::string& id) override;
    void host_activate(const std::string& id) override;

private:
    static LRESULT CALLBACK window_proc(HWND, UINT, WPARAM, LPARAM);
    LRESULT handle(UINT, WPARAM, LPARAM);
    bool create();
    void dispatch(std::string id);
    void scroll(float delta);
    void paint_note();
    void update_material(bool glass);
    void update_leader();
    friend class MainWindow;
    ViewContext& ctx_;
    HWND hwnd_ = nullptr;
    HWND leader_ = nullptr;
    Canvas canvas_;
    Scene scene_;
    Interaction interaction_;
    CalloutMotion motion_;
    int turn_ = 0;
    Palette palette_ = make_palette(false, false);
    std::unique_ptr<Accessibility> access_;
    RECT frame_{}, anchor_{};
    float dpi_ = 96, width_ = 0, text_scale_ = 1;
    int step_ = 0;
    UINT_PTR serial_ = 0;
    bool tracking_ = false, glass_ = false, untinted_ = false;
};

}  // namespace szu::app
