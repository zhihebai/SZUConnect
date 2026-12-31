#pragma once
#include "szu/win/text.hpp"
#include <shellapi.h>

#include <optional>
#include <string>
#include <string_view>

#include "brand_icon.hpp"
#include "controller.hpp"

namespace szu::app {

struct CompactStatus;

enum TrayCommand : UINT {
    kCmdOpen = 40001, kCmdCheck, kCmdLogin, kCmdPause, kCmdResume, kCmdQuit = 40006,
    kCmdFull, kCmdHistory, kCmdDetails, kCmdSettings, kCmdHelp, kCmdUpdates, kCmdAbout, kCmdMore
};
static_assert(kCmdQuit == 40006);

struct TrayApi {
    static UINT track_popup(HMENU list, UINT flags, int x, int y, HWND hwnd);
    decltype(&Shell_NotifyIconW) send = Shell_NotifyIconW;
    decltype(&Shell_NotifyIconGetRect) bounds = Shell_NotifyIconGetRect;
    decltype(&SetTimer) set_timer = SetTimer;
    decltype(&track_popup) track = track_popup;
    decltype(&GetKeyState) key_state = GetKeyState;
};

class Tray {
public:
    enum class Notice { connection, update, test };
    enum class Login { unavailable, form, connect };
    static constexpr UINT_PTR timer = 0x5310;
    explicit Tray(TrayApi api = {}) : api_(api) {}
    void bind(const AppController& app) { app_ = &app; }
    void add(HWND hwnd, HINSTANCE instance);
    void update(const std::string& state, bool taskbar_dark, const std::wstring& tooltip, bool reduce_motion = false);
    // Host-driven progress: 0 is the normal status, 1 points back to the taskbar.
    void set_collapse(double progress, UINT edge, bool reduce_motion = false);
    void tick();
    void suspend_motion();
    void remove();
    bool notify(const std::wstring& title, const std::wstring& message, Notice notice = Notice::connection);
    void withdraw(Notice notice = Notice::connection);
    void clear_issue();
    bool test_notice();
    bool notice_pending();
    std::optional<Notice> balloon_event(UINT event);
    std::optional<ULONGLONG> retry_delay(ULONGLONG now = GetTickCount64()) const;
    bool announce_update(std::string_view version, ULONGLONG now = GetTickCount64());
    bool update_issue(const EngineSnapshot& snapshot, const CompactStatus& status, bool enabled, bool visible,
                      ULONGLONG now = GetTickCount64());
    using LoginRequest = std::optional<AppController::LoginOrigin>;
    [[nodiscard]] LoginRequest show_menu(HWND hwnd, const EngineSnapshot& snapshot, int x, int y,
                                        bool expanded_history = false, bool expanded_network = false);
    [[nodiscard]] LoginRequest show_more(HWND hwnd, const EngineSnapshot& snapshot, int x, int y,
                                        bool expanded_history, bool expanded_network);
    void show_checks(HWND hwnd, const EngineSnapshot& snapshot, int x, int y);
    void set_update_version(std::string_view version) { update_version_ = version; }
    bool menu_open() const { return menu_open_; }
    bool ready() const { return added_; }
    bool version4() const { return v4_; }
    bool icon_rect(RECT& bounds);
    design::TrayMark mark() const {
        return glyphs_.ready() ? glyphs_.mark() : TrayGlyphs::for_state(state_);
    }
    bool has_mark() const { return glyphs_.ready(); }
    bool prepare_smoke_mark(const AppController& fixture, int pixels) {
        return !app_ && !data_.hWnd && !added_ && fixture.offline_smoke() &&
               glyphs_.get(state_, dark_, pixels, false, 0) != nullptr;
    }
    bool select(UINT event);
    bool accepts(UINT command, const EngineSnapshot& snapshot) const;
    static Login login(const EngineSnapshot& state);
    static bool valid_selection(UINT command, const EngineSnapshot& shown, const EngineSnapshot& current, double age);
    static void dispatch_menu_command(HWND hwnd, UINT command);

private:
    enum class Menu { panel, tray, checks };
    LoginRequest menu(HWND hwnd, const EngineSnapshot& snapshot, int x, int y, Menu kind, bool history, bool network);
    void publish(bool refresh, bool check_visibility);
    bool schedule(UINT ms);
    TrayApi api_;
    NOTIFYICONDATAW data_{};
    TrayGlyphs glyphs_;
    bool added_ = false, v4_ = false, menu_open_ = false, visible_ = false;
    bool dark_ = true, reduced_ = false;
    double collapse_ = 0;
    UINT edge_ = ABE_BOTTOM;
    int pixels_ = 0;
    UINT timer_interval_ = 0, last_select_ = 0;
    ULONGLONG select_at_ = 0;
    double visibility_checked_at_ = 0;
    std::string state_ = "idle";
    std::string update_version_;
    std::wstring tooltip_;
    const AppController* app_ = nullptr;
    std::optional<Notice> notice_;
    ULONGLONG notice_started_ = 0;
    std::optional<std::uint64_t> issue_epoch_;
    std::optional<ULONGLONG> last_issue_time_;
    struct Delivery {
        std::string key;
        ULONGLONG retry_at = 0;
        unsigned attempts = 0;
        bool ready(std::string_view next, ULONGLONG now);
        bool finish(bool accepted, ULONGLONG now);
    } issue_delivery_, update_delivery_;
    std::uint64_t consumed_automatic_id_ = 0;
    const EngineSnapshot* menu_snapshot_ = nullptr;
    UINT menu_command_ = 0;
    double menu_started_ = 0;
};

}  // namespace szu::app
