#pragma once
#include "szu/win/text.hpp"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "accessibility.hpp"
#include "canvas.hpp"
#include "controller.hpp"
#include "compact_window.hpp"
#include "scene.hpp"
#include "theme.hpp"
#include "tray.hpp"
#include "tray_popup.hpp"
#include "updates.hpp"
#include "views.hpp"
#include "offline_smoke.hpp"
#include "info_popover.hpp"
#include "tutorial_note.hpp"

namespace szu::app {

inline constexpr wchar_t kWindowClass[] = L"SZUConnect.MainWindow.v1";

class MainWindow final : public AccessHost {
public:
    MainWindow(HINSTANCE instance, bool read_only, bool background, bool offline_smoke = false, int timeout_ms = 10000);
    ~MainWindow() override;
    bool create();
    void show();
    int run();
    const SmokeResult& smoke_result() const { return smoke_result_; }
    const RuntimeEvidence* runtime_evidence() const { return app_ ? &app_->runtime_evidence() : nullptr; }

    HWND host_window() const override { return hwnd_; }
    const Scene& host_scene() const override { return scene_; }
    float host_scale() const override { return dpi_ / 96.0f; }
    std::string host_focus() const override;
    bool host_interactive() const override {
        return hwnd_ && IsWindowEnabled(hwnd_) && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) &&
               !hiding_ && !scene_dirty_ && !quitting_ && !(owner_ && owner_->quitting_) &&
               !(owner_ ? owner_->exit_prompt_ : exit_prompt_) && !visuals_paused();
    }
    void host_set_focus(const std::string& id) override {
        if (!host_interactive()) return;
        if (popup_.ready() && tray_transition_.opening()) finish_popup(true);
        set_focus(id, true);
    }
    void host_activate(const std::string& id) override;

private:
    static LRESULT CALLBACK window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK edit_proc(HWND edit, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR ref);
    LRESULT handle(UINT message, WPARAM wparam, LPARAM lparam);
    bool on_created();
    bool size_for_client();
    bool resize_for_page();
    static int compact_content_height(const Scene& scene, const UiState& ui, bool tool);
    void fit_compact_window();
    void toggle_panel_width();
    void navigate_compact(const std::string& destination, bool from_tray = false);
    bool back_compact();
    bool has_open_work() const;
    bool has_unsaved_input() const;
    bool can_exit_for_maintenance() const;
    void begin_shutdown();
    class ExitDialogScope {
    public:
        explicit ExitDialogScope(MainWindow& root);
        ~ExitDialogScope();
        ExitDialogScope(const ExitDialogScope&) = delete;
        ExitDialogScope& operator=(const ExitDialogScope&) = delete;
    private:
        MainWindow& root_;
        std::vector<HWND> disabled_;
    };
    bool exit_prompt_ = false;
    bool handle_compact_message(UINT message, WPARAM wparam, LPARAM lparam);
    bool handle_signal(UINT message, WPARAM wparam, LPARAM lparam);
    void update_notices(const EngineSnapshot& snap, const CompactStatus& status);
    void observe_panel_feedback(const EngineSnapshot& snap, double now);
    void show_recovery_feedback();
    struct RecoveryObservation {
        bool current(const EngineSnapshot& snap, double now) const;
        void observe(const EngineSnapshot& snap, double now, bool hidden = true);
        std::optional<double> take(const EngineSnapshot& snap, const CompactStatus& state, double now);
        std::uint64_t epoch = 0, completed = 0;
        std::optional<std::uint64_t> generation;
        std::optional<double> prior_attempt, offline_since, restored;
        bool automatic = false;
    } recovery_;
    std::optional<std::string> last_panel_network_;
    void sync_updates();
    void refresh_windows();
    void schedule_updates();
    void refresh_shortcuts();
    void rebuild_tooltips();
    void cancel_signal();
    void stop_signal_timer();
    void update_signal_timer();
    bool control_motion_allowed() const;
    void update_looks(Scene& scene, const Interaction& shown);
    bool sample_sheet(Scene& scene, double now, bool animate);
    void settle_control_motion(bool fields_changed);
    void stop_control_motion();
    void prepare_field_previews();
    void advance_scroll();
    WidgetMotion control_motion_;
    StationMotion station_motion_;
    std::vector<Widget> closing_facts_;
    MotionTrack detach_menu_;
    MotionTrack scroll_;                 // 滚轮滚动的缓动
    bool scroll_right_ = false, edits_waiting_ = false;
    std::string control_view_, control_sheet_;
    double sheet_since_ = -1, sheet_elapsed_ = 0;
    struct SheetExit {
        Scene image;
        double until;
        int tab;
    };
    std::optional<SheetExit> sheet_exit_;
    int control_tab_ = -1;
    void stop_visual_timers();
    void watch_visibility();
    void unwatch_visibility();
    void set_visual_pause(VisualPause::Reason reason, bool active);
    bool visuals_paused() const noexcept { return (owner_ ? owner_ : this)->visual_pause_.paused(); }
    static constexpr UINT kRemaskPassword = WM_APP + 42;
    bool exercise_controls_ = false;
    static constexpr UINT kClosePresentation = WM_APP + 27;
    struct ToolReturn {
        HWND window = nullptr;
        UINT_PTR presentation = 0;
        std::string focus;
    } tool_return_;
    void open_tool(const std::string& name, const std::string& destination, MainWindow* caller = nullptr);
    MainWindow* ensure_tool(const std::string& name);
    MainWindow* current_tutorial();
    bool tray_guide() const;
    RECT guide_tray_anchor();
    void show_tray_guide(bool focus);
    void show_tutorial_step(int step);
    void anchor_guide_panel();
    void finish_tutorial(bool completed = false);
    void refresh_tutorial(bool move_only = false);
    bool create_tool();
    void close_tool(bool animate = false);
    void finish_tool_exit();
    void show_test_result(const char* message);
    static constexpr UINT_PTR test_result_timer = 0x5319;
    static constexpr UINT_PTR tool_exit_timer = 0x5314;
    bool confirm_settings_change(const std::string& destination);
    void resolve_settings_change(bool save);
    struct AccountChange {
        std::string target;
        std::uint64_t draft, epoch;
        std::optional<std::uint64_t> generation;
        CampusArea area;
    };
    std::optional<AccountChange> account_change_;
    void smoke_step();
    bool check_compact_host();
    bool capture_compact_scenes();
    void rebuild(bool prepare_hidden = false);
    void update_visual_timers();
    RECT spinner_bounds() const;
    bool shows_countdown() const;
    void request_rebuild();
    void finish_tool_reveal();
    void layout_edits();
    HWND ensure_edit(const std::string& id, bool secret);
    void load_edit_text(const std::string& id, HWND edit);
    void on_edit_changed(HWND edit);
    std::string edit_id(HWND edit) const;
    void apply_theme();
    void activate(const std::string& id, bool from_keyboard = false);
    bool action_target_ready(const Widget& item);
    void set_focus(const std::string& id, bool keyboard);
    void move_focus(int delta);
    void scroll_into_view(const Widget& w);
    void scroll_by(float dy, std::optional<float> x = std::nullopt);
    bool on_key(WPARAM key, bool repeated = false);
    void open_overlay(const std::string& name);
    void close_overlay();
    void open_info(const std::string& topic);
    void refresh_info(bool keyboard = false, bool opening = false);
    void dismiss_info();
    void update_tray(bool prepare_only = false);
    void menu_login(AppController::LoginOrigin origin);
    void show_and_focus();
    void show_from_shell(bool focus, WPARAM pos = 0, UINT event = 0);
    void present_window(bool focus);
    void hide_to_tray();
    bool paint_frame(bool smoke_progress = true);
    bool verify_smoke_window_presentation();
    float width_dip() const;
    float height_dip() const;
    void cancel_press();
    void end_presentation();
    void focus_history_search();
    bool history_focus_pending_ = false;
    void schedule_dismissal(bool enable);
    void dismiss_if_outside(ULONGLONG now, bool button_down, HWND foreground);
    bool locate_tray_icon(WPARAM pos, UINT event, bool reanchor = false);
    void update_frame_margins();

    HINSTANCE instance_;
    HWND hwnd_ = nullptr;
    bool read_only_;
    bool background_;
    bool offline_smoke_;
    int smoke_timeout_ms_;
    SmokeResult smoke_result_;
    bool smoke_started_ = false;
    unsigned smoke_scene_builds_ = 0;
    unsigned smoke_clear_before_cover_ = 0;
    unsigned smoke_copy_announcements_ = 0;
    unsigned smoke_export_announcements_ = 0;
    int exit_code_ = 0;
    float dpi_ = 96.0f;
    Canvas canvas_;
    Scene scene_;
    Interaction interaction_;
    UiState ui_;
    Palette palette_ = make_palette(false, false);
    std::shared_ptr<AppController> app_;
    MainWindow* owner_ = nullptr;
    std::unique_ptr<UpdateService> updates_;
    std::map<std::string, std::unique_ptr<MainWindow>> tools_;
    std::unique_ptr<ViewContext> ctx_;
    std::unique_ptr<Accessibility> access_;
    std::unique_ptr<InfoPopover> info_;
    std::unique_ptr<TutorialNote> tutorial_;
    bool initial_guide_ = false;
    std::string info_topic_, info_anchor_, activation_id_;
    std::map<std::string, HWND> edits_;
    std::map<std::string, std::wstring> edit_labels_;
    std::string network_edit_role_;
    std::set<std::string> visible_edits_;
    HFONT edit_font_ = nullptr;
    bool native_edit_fallback_ = false;
    bool in_action_ = false, hiding_ = false;
    UINT_PTR presentation_ = 1, dismiss_presentation_ = 0;
    ULONGLONG dismiss_after_ = 0;
    bool occlusion_stopped_signal_ = false;
    bool rebuild_requested_ = false;
    bool scene_dirty_ = true;
    bool syncing_edits_ = false;
    std::uint64_t observed_draft_revision_ = 0;
    std::uint64_t local_edit_revision_ = 0;
    void clear_edit(const std::string& id);
    void clear_account_edits();
    bool keyboard_cues_ = false;
    HWND space_focus_edit_ = nullptr;
    bool reduce_motion_ = false;
    bool signal_timer_armed_ = false;
    bool spin_timer_armed_ = false;
    bool clock_timer_armed_ = false;
    std::optional<double> history_deadline_;
    unsigned paint_retry_ms_ = 0;
    RECT spin_damage_{};
    VisualPause visual_pause_;
    HPOWERNOTIFY display_watch_ = nullptr;
    bool session_watch_ = false;
    UINT_PTR signal_timer_ = 0x6000;
    bool signal_down_ = false;
    bool signal_inside_ = false;
    std::shared_ptr<const motion::Timeline> pressed_history_;
    std::optional<motion::Id> previewed_history_gap_;
    std::optional<CompactRevision> pressed_signal_revision_;
    std::optional<CompactRevision> previous_revision_;
    std::string previous_navigation_;
    std::string previous_network_selection_, previous_website_selection_;
    std::function<void(ViewContext&, const std::string&)> pending_network_rename_;
    std::string pending_update_banner_;
    bool composing_ = false;
    bool refresh_queued_ = false;
    HWND tooltip_ = nullptr;
    std::vector<std::wstring> tooltip_content_;
    bool taskbar_dark_ = true;
    bool quitting_ = false;
    Appearance applied_appearance_ = Appearance::system;
    bool theme_applied_ = false;
    bool tracking_mouse_ = false;
    int frame_height_px_ = 0;
    Tray tray_;
    CompactWindow compact_window_;
    TrayPopup popup_;
    motion::TrayTransition tray_transition_;
    UINT tray_edge_ = ABE_BOTTOM;
    Page closing_page_ = Page::connection;
    bool closing_details_ = false;
    bool popup_drawing_ = false, exercise_popup_ = false;
    bool restore_attached_ = false;
    bool popup_refit_ = false;
    struct DetachLayout {
        SIZE size{};
        Scene scene;
    };
    std::optional<DetachLayout> detach_client_;
    double popup_test_time_ = 0;
    struct FrameTiming { double start = 0, painted = 0, end = 0; };
    FrameTiming smoke_frame_{};
    struct OpeningTiming {
        double start{}, anchor{}, fitted{}, scene{}, backdrop{}, rebuilt{}, clock{}, prepare{}, clear{}, first{}, shown{}, aligned{}, ready{};
        double resize_ms{}, moving{}, initial_extent{}, direct{}, direct_extent{};
        TrayPopup::FlightTiming layer{};
    } smoke_open_{};
    void report_opening(const FrameTiming& queued, double end) const;
    std::uint64_t content_generation_ = 0, popup_generation_ = 0;
    double popup_clock() const;
    bool consistent_popup_press(UINT message, LPARAM data) const;
    int backdrop_requested_ = 1;
    bool backdrop_initialized_ = false, transparency_allowed_ = false, untinted_blur_ = false;
    bool popup_motion_allowed() const;
    bool can_animate_popup() const;
    bool start_popup_clock();
    void stop_popup_clock();
    void advance_popup(double now);
    void start_popup(bool opening, std::optional<double> launch = std::nullopt);
    void schedule_renderer();
    void finish_popup(bool expanded);
    void update_popup_backdrop();
    void refresh_transparency();
    bool check_tray_popup();
    std::string restore_focus_;
    std::vector<std::string> overlay_focus_;
    HPOWERNOTIFY power_ = nullptr;
    UINT taskbar_created_ = 0;
    std::wstring last_headline_, last_update_result_, last_test_result_;
    std::optional<std::uint64_t> last_export_announcement_;
    float spin_ = 0;
    std::deque<std::string> pending_activations_;
};

}  // namespace szu::app
