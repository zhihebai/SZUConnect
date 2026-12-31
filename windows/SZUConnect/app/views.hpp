// Page, sheet and tutorial builders. They only read the controller and UiState and describe widgets;
// actions call back into the controller or change UiState and ask the window to rebuild.
#pragma once
#include <functional>
#include <array>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "controller.hpp"
#include "compact_status.hpp"
#include "scene.hpp"
#include "szu/presentation.hpp"

namespace szu::app {

enum class Page { connection, records, settings };
inline constexpr std::array kGuideSteps{
    "welcome", "panel", "marks", "detection", "history", "network", "more",
    "account", "area", "memory", "recovery", "wifi",
    "probe", "websites", "direct", "appearance", "startup", "pin", "updates", "finish"};

constexpr int guide_step(std::string_view name) {
    for (std::size_t i = 0; i < kGuideSteps.size(); ++i)
        if (name == kGuideSteps[i]) return int(i + 1);
    return 0;
}

constexpr std::string_view guide_name(int step) {
    return kGuideSteps[step > 0 && step <= int(kGuideSteps.size()) ? step - 1 : 0];
}

constexpr int first_settings_guide_step(int tab) {
    return guide_step(tab == 0 ? "account" : tab == 1 ? "probe" : "appearance");
}

struct WebsiteDetails {
    std::string target_id;
    bool follow_system_proxy = true;
    std::uint64_t epoch = 0, report_revision = 0;
    std::optional<std::uint64_t> generation;
    std::optional<double> checked_at;

    std::optional<WebsiteCheck> resolve(const AppController& app, const EngineSnapshot& snap,
                                        double now = AppController::wall_now()) const;
};

struct HistoryTimeline;
enum class HistoryFilter { incidents, samples, events };

struct HistoryPageState {
    HistoryFilter filter = HistoryFilter::incidents;
    bool failures_only = false, searching = false, exporting = false;
    bool newer = false, older = false, expandable = false;
    std::optional<std::uint64_t> selection;
    std::vector<std::uint64_t> rows;
    bool operator==(const HistoryPageState&) const = default;
};

struct UiState {
    Page page = Page::connection;
#ifdef SZU_VIEW_TESTING
    bool compact = false;
    bool account_expanded = false;
    bool websites_expanded = false;
    bool setup_expanded = true;
#else
    static constexpr bool compact = true;
#endif
    std::string tool;
    bool anchored = false;
    bool auto_login_prompt = false;
    bool home_form_suspended = false;
    bool home_inline_footer = false;
    bool home_taskbar_hint = false, home_taskbar_offered = false;
    std::wstring home_feedback;
    double home_feedback_until = 0;
    std::uint64_t home_feedback_epoch = 0;
    std::optional<std::uint64_t> home_recovery_id;
    std::uint64_t home_changed_epoch = 0;
    double home_changed_until = 0;
    bool home_form_offered = false;
    bool home_enable_after_save = false;
    bool home_reduced_motion = false;
    CompactRevision home_form_revision;
    std::uint64_t home_form_generation = 0;
    CampusArea home_form_area = CampusArea::automatic;
    struct AreaBaseline {
        CampusArea area;
        std::uint64_t epoch;
        std::optional<std::uint64_t> account;
    };
    std::optional<AreaBaseline> home_area_baseline;

    bool home_area_pending(const EngineSnapshot& snap) const {
        return home_area_baseline && home_form_area != home_area_baseline->area && home_form_area != snap.area;
    }

    bool home_area_current(const EngineSnapshot& snap) const {
        return home_area_baseline && home_area_baseline->epoch == snap.epoch &&
            home_area_baseline->account == snap.generation && home_area_baseline->area == snap.area;
    }

    void confirm_home_area(const EngineSnapshot& snap) {
        home_area_baseline = AreaBaseline{snap.area, snap.epoch, snap.generation};
    }

    void begin_home_area(const EngineSnapshot& snap) {
        if (home_area_pending(snap)) return;
        home_form_area = snap.area;
        confirm_home_area(snap);
    }

    void finish_home_area() { home_area_baseline.reset(); }

    bool home_form_had_draft = false;
    std::optional<std::uint64_t> home_denied_epoch;
    // Local prompt suppression only. No identifier here is authorization or persistent storage.
    std::vector<std::string> declined_attachments;
    void decline_prompt(const EngineSnapshot& snap, const AppController& app);
    std::optional<std::uint64_t> declined_prompt(const EngineSnapshot& snap, const AppController& app) const;
    std::optional<CompactStatus> home_presentation;
    ULONGLONG home_last_check = 0;
    bool notifications_enabled = false;
    bool update_preferences_writable = false;
    bool updates_enabled = true;
    bool update_checking = false;
    bool update_background_checking = false;
    bool update_available = false;
    bool update_dismissed = false;
    bool update_can_install = false;
    bool update_installing = false;
    std::uint64_t update_offer_id = 0;
    std::wstring update_version;
    std::wstring update_notes;
    std::wstring update_message;
    std::string test_notice_feedback;
    std::wstring help_search;
    std::vector<std::string> collapsed_help_matches;
    std::array<float, 3> settings_scroll{};
    int visible_settings_tab = -1;
    int settings_tab = 0;
    bool settings_edit_account = false;
    std::string settings_website_selection;
    bool settings_guard_expanded = false;
    bool settings_wifi_expanded = false;
    std::string settings_network_selection;
    std::size_t history_limit = 8;
    std::size_t history_offset = 0;
    std::uint64_t history_revision = 0;
    HistoryPageState history_page;
    float history_scroll = 0;
    float details_scroll = 0;
    bool was_showing_history = false;
    bool was_showing_details = false;
    HistoryFilter history_filter = HistoryFilter::incidents;
    std::optional<std::size_t> history_hover;
    std::optional<std::uint64_t> history_hover_gap;
    bool set_history_hover(std::optional<std::size_t> sample = {}, std::optional<std::uint64_t> gap = {}) {
        if (!sample) gap.reset();
        if (history_hover == sample && history_hover_gap == gap) return false;
        history_hover = sample;
        history_hover_gap = gap;
        return true;
    }
    std::optional<std::uint64_t> history_selection;
    std::shared_ptr<const HistoryTimeline> history_timeline;
    bool history_searching = false;
    Page return_page = Page::connection;
    bool return_network = false;
    float return_scroll = 0;
    std::string return_focus;
    float caption_width = 138;
    float caption_height = 56;
    float toolbar_height = 56;
    bool maximized = false;
    std::vector<std::string> overlays;  // modal sheets above the real page and optional guide
    int tutorial_step = 1;              // one-based index into kGuideSteps
    bool tutorial_visible = false;
    double tutorial_entered_at = 0;
    bool show_password = false;
    bool reload_account_inputs = false;
    bool failures_only = false;
    bool advanced_network = false;
    int detail_station = 0;
    bool proxy_rules_expanded = false;
    int proxy_assistant_client = -1;  // session-only: three file formats, or the local client guide
    bool proxy_client_picker = true;
    bool proxy_file_choices_expanded = false;
    bool proxy_advanced_expanded = false;
    bool proxy_verge_tun_expanded = false;
    bool help_quick_start_expanded = false;
    std::vector<std::string> expanded_help_faq;  // session-only disclosure state; answers start collapsed
    bool licenses_expanded = false;
    bool feedback_example_expanded = false;
    std::vector<std::string> expanded_licenses;
    bool showing_samples = false;
    std::wstring search;                // mirrors the records search EDIT
    std::string network_name_id;
    std::optional<std::uint64_t> network_forget_epoch;
    std::uint64_t confirmation_serial = 0;
    std::optional<std::uint64_t> delete_draft_revision;
    std::optional<std::uint64_t> delete_account_generation;
    std::optional<std::uint64_t> network_confirmation_epoch;
    std::optional<std::vector<std::pair<std::string, double>>> network_confirmation_targets;

    void edit_history_search(std::wstring text, Layer& pane) {
        search = std::move(text);
        history_limit = 8;
        history_offset = 0;
        if (!compact) pane.scroll = 0;
    }

    static bool edits_network(std::string_view name) {
        return name == "memoryForgetAll" || name == "memoryForget" || name == "memoryRename" || name == "wifiName";
    }

    void begin_confirmation() {
        ++confirmation_serial;
        bool deleting_account = false, editing_network = false;
        for (const auto& sheet : overlays) {
            deleting_account = deleting_account || sheet == "accountDelete";
            editing_network = editing_network || edits_network(sheet);
        }
        if (!deleting_account) {
            delete_draft_revision.reset();
            delete_account_generation.reset();
        }
        if (!editing_network) {
            network_confirmation_epoch.reset();
            network_confirmation_targets.reset();
        }
    }

    struct NameBaseline {
        std::string id;
        bool wifi;
        std::wstring original;
    };
    std::optional<NameBaseline> network_name_baseline;
    std::wstring network_name_draft;
    std::string network_name_error;
    std::wstring internet_url;          // add-URL draft only; selected sites live in controller config

    void begin_network_edit(const std::string& id, bool wifi, std::wstring initial) {
        network_name_id = id;
        network_name_draft = initial;
        network_name_baseline = NameBaseline{id, wifi, std::move(initial)};
        network_name_error.clear();
    }

    bool network_edit_matches(std::string_view sheet) const {
        return network_name_baseline && network_name_baseline->id == network_name_id &&
            sheet == (network_name_baseline->wifi ? "wifiName" : "memoryRename");
    }

    bool network_edit_pending() const {
        if (!network_name_baseline || network_name_draft == network_name_baseline->original) return false;
        for (const auto& sheet : overlays)
            if (network_edit_matches(sheet)) return true;
        return false;
    }

    void clear_network_edit() {
        network_name_baseline.reset();
        network_name_id.clear();
        network_name_draft.clear();
        network_name_error.clear();
    }

    bool pending_input(const EngineSnapshot& snap) const {
        return !internet_url.empty() || home_area_pending(snap) || network_edit_pending();
    }

    std::optional<WebsiteDetails> website_details;
    void clear_website_details() noexcept { website_details.reset(); }
    std::string internet_error;
    bool clear_internet_input = false;
    std::string home_focus;             // route old entry points to one inline home section
    std::string account_feedback;       // copy key
    std::string uninstall_feedback;     // copy key
    std::string records_feedback;       // copy key
    std::uint64_t records_copy_revision = 0;
    enum class CopyNotice { none, network, records };
    CopyNotice copy_notice = CopyNotice::none;
    std::string copied;                 // widget id currently showing "已复制"
    std::string selected_sample_key;   // session-only sample fingerprint + duplicate ordinal; empty = none

    void reset_about_presentation() {
        licenses_expanded = false;
        feedback_example_expanded = false;
        expanded_licenses.clear();
        copied.clear();
        uninstall_feedback.clear();
    }
};

struct ViewContext {
    AppController& app;
    UiState& ui;
    HWND hwnd;
    std::function<void()> refresh;                   // rebuild + repaint after UiState changes
    std::function<void(const std::string&)> open;    // push an overlay
    std::function<void()> close;                     // pop the top overlay
    std::function<void(const std::string&)> copied;  // show "已复制" on a widget for a moment
    UiState* panel = nullptr;
    std::function<void(int)> show_guide_step{};
    std::function<void()> complete_guide{};
    std::function<void(const std::wstring&, std::uint64_t)> install_update{};

    bool pending_area(const EngineSnapshot& snap) const {
        return (panel ? *panel : ui).home_area_pending(snap);
    }
};

void close_name_editor(ViewContext& ctx);
void select_direct_format(ViewContext& ctx, int selected);

struct Link {
    const char* key;
    const char* url;
};
extern const Link kOfficialLinks[11];

void build_scene(Scene& scene, Canvas& canvas, ViewContext& ctx, float width, float height);
std::wstring_view compact_tooltip_text(const Widget& item);
float focus_scroll_margin(const Widget& item, const Layer& pane);
void fit_guard_disclosure(Scene& scene, float viewport_bottom);

// helpers shared by the view files
std::wstring T(std::string_view key);
std::wstring F(std::string_view key, const std::vector<std::pair<std::string_view, std::string>>& values);
std::string U(std::string_view key);  // UTF-8 copy text
std::string clock_text(double unix_seconds, bool with_date = false);
std::string stamp_text(double unix_seconds);   // "MM-DD HH:MM:SS"
std::string clock_seconds(double unix_seconds); // "HH:MM:SS"
std::wstring info_label(const std::string& topic);  // accessible name of a section ⓘ button
std::vector<ChipSpec> check_chips(Builder&, ViewContext&, const EngineSnapshot&, const std::optional<InternetCheckReport>&);
void build_page(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p);
void build_inline_guard(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void build_egress_notice(Builder& b, ViewContext& ctx, const std::string& id);
void build_overlay(Builder& b, ViewContext& ctx, const std::string& name, const EngineSnapshot& snap, const status::Presentation& p);
#ifdef SZU_VIEW_TESTING
void build_inline_account(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void build_home_section_header(Builder& b, ViewContext& ctx, const std::string& id, const std::string& icon,
    const std::wstring& title, const std::string& info_topic, bool expanded, bool collapsible,
    std::function<void()> toggle, const std::wstring& summary = {});
void build_network_comparison(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void build_network_details(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void build_website_strategy(Builder& b, ViewContext& ctx, const EngineSnapshot& snap);
void build_account_deletion_actions(Builder& b, ViewContext& ctx);
#endif
bool compact_dialog(const std::string& name);   // 哪些弹层用统一的窗口内对话框
void build_compact_confirmation(Builder& b, ViewContext& ctx, const std::string& name,
                                const EngineSnapshot& snap, float available_height);
void build_tutorial_coach(Builder& b, ViewContext& ctx, const EngineSnapshot& snap, const status::Presentation& p);
void focus_tutorial(ViewContext& ctx);
int tutorial_settings_tab(int step);
void prepare_tutorial_page(ViewContext& ctx);
float build_tutorial_note(Scene& scene, Canvas& canvas, ViewContext& ctx, float width, float height);

}  // namespace szu::app
