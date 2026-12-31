#include "tray.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>
#include <vector>

#include "compact_motion.hpp"
#include "compact_status.hpp"
#include "controller.hpp"
#include "shared_copy.hpp"
#include "menu_flyout.hpp"

namespace szu::app {
namespace {

std::wstring text(std::string_view key) { return win::widen(copy::text(key)); }

auto website_scope(const AppController& app) {
    std::vector<std::pair<std::string, std::string>> selected;
    for (const auto& target : app.website_targets())
        if (target.enabled) selected.emplace_back(target.id, target.url);
    return std::pair{app.website_follow_system_proxy(), std::move(selected)};
}

bool enabled(UINT command, const EngineSnapshot& s) {
    switch (command) {
        case kCmdFull:
        case kCmdCheck:
            return !s.busy && !s.sleeping;
        case kCmdLogin:
            return Tray::login(s) != Tray::Login::unavailable;
        case kCmdUpdates:
            return !s.read_only;
        case kCmdPause:
            return !s.read_only && s.mode == MonitoringMode::recover && !s.paused;
        case kCmdResume:
            return !s.read_only && !s.busy && !s.sleeping && s.mode == MonitoringMode::recover &&
                   s.has_saved && !s.unsaved_changes && s.paused && s.pause_reason == HoldReason::userPaused &&
                   !s.recovery_write_failed && !s.submission_pending && s.status != EngineStatus::security &&
                   s.status != EngineStatus::uncertain && s.status != EngineStatus::rejected && compact_user_pause(s);
        default: return command >= kCmdOpen && command <= kCmdMore;
    }
}

bool available(UINT command, const CompactStatus& status) {
    if (command == kCmdCheck || command == kCmdFull)
        return status.refresh_enabled || status.offers(command == kCmdCheck ? "check" : "complete");
    if (command == kCmdResume) return status.offers("resume");
    if (command == kCmdLogin)
        return status.refresh_enabled && (status.offers("login") || status.offers("loginForm") || status.auto_needs_account);
    return true;
}

struct Issue {
    std::string_view title, detail;
};

Issue connection_issue(const EngineSnapshot& s, const CompactStatus& status) {
    if (s.recovery_write_failed && (status.offers("guard") || status.offers("complete")))
        return {"app.name", s.recovery_unreadable ? "compact.state.journal" : "compact.state.writeFailed"};
    if (status.offers("update")) return {"status.rejected.headline", "tray.notice.credentials"};
    if (status.offers("teaching")) return {"compact.state.area", "tray.notice.area"};
    if (status.offers("proxyAssistant")) return {"tray.notice.unrecognized", "tray.notice.direct"};
    const bool needs_tls_check = s.can_recheck_tls && status.offers("verify") &&
                                 (status.headline == "compact.state.stopped" || status.protected_online);
    const bool needs_tls_probe = status.offers("complete") &&
                                 (status.headline == "compact.state.stopped" || status.detail == "compact.state.security");
    if (!s.can_release_tls && (needs_tls_check || needs_tls_probe))
        return {"compact.state.stopped", "compact.state.security"};
    if (status.headline == "compact.state.uncertain" || status.detail == "compact.state.pastUnknown" ||
        (status.offers("complete") && s.status == EngineStatus::uncertain))
        return {"compact.state.uncertain", "tray.notice.uncertain"};
    if (status.headline == "compact.state.service" && !status.protected_online && !s.submission_pending &&
        !s.multiple_networks && (s.status == EngineStatus::unavailable || s.status == EngineStatus::unconfirmed ||
        s.required_campus_verification == Discovery::unconfirmed))
        return {"tray.notice.campus", "tray.notice.unsent"};
    return {};
}

bool bright_text(COLORREF value) {
    return 299 * GetRValue(value) + 587 * GetGValue(value) + 114 * GetBValue(value) >= 128000;
}

}  // namespace

Tray::Login Tray::login(const EngineSnapshot& s) {
    const bool repair_login = s.repair_login_allowed();
    if (s.busy || s.sleeping || s.read_only || s.mode == MonitoringMode::observe || !s.network_available ||
        (!repair_login && (s.recovery_repaired || s.paused || !s.holds.empty() || s.status == EngineStatus::security)) ||
        s.cooldown_remaining || s.recovery_write_failed ||
        s.conflicting_campus_hints || s.needs_selection || s.status == EngineStatus::uncertain ||
        s.status == EngineStatus::rejected ||
        s.auto_login == AutoLoginState::limited) return Login::unavailable;
    return s.has_saved && !s.unsaved_changes ? Login::connect : Login::form;
}

bool Tray::icon_rect(RECT& bounds) {
    visible_ = false;
    if (!added_) return false;
    NOTIFYICONIDENTIFIER icon{};
    icon.cbSize = sizeof icon;
    icon.hWnd = data_.hWnd;
    icon.uID = data_.uID;
    visible_ = api_.bounds(&icon, &bounds) == S_OK && !IsRectEmpty(&bounds) &&
               MonitorFromRect(&bounds, MONITOR_DEFAULTTONULL) != nullptr;
    visibility_checked_at_ = motion_clock();
    return visible_;
}

bool Tray::schedule(UINT ms) {
    if (!data_.hWnd) return false;
    if (ms == timer_interval_) return true;
    if (!ms) KillTimer(data_.hWnd, timer);
    else if (!api_.set_timer(data_.hWnd, timer, ms, nullptr)) {
        KillTimer(data_.hWnd, timer);
        timer_interval_ = 0;
        return false;
    }
    timer_interval_ = ms;
    return true;
}

void Tray::publish(bool refresh, bool check_visibility) {
    if (!data_.hWnd) return;
    const double now = motion_clock();
    if (!reduced_ && (check_visibility || now - visibility_checked_at_ > .7)) {
        RECT bounds{};
        icon_rect(bounds);
    }
    const UINT dpi = GetDpiForWindow(data_.hWnd);
    const int pixels = GetSystemMetricsForDpi(SM_CXSMICON, dpi ? dpi : GetDpiForSystem());
    const bool animate = !reduced_ && visible_ && !limit_motion();
    const double collapse = animate ? collapse_ : (collapse_ >= .5 ? 1. : 0.);
    HICON icon = glyphs_.get(state_, dark_, pixels, animate, now, collapse, edge_);
    if (icon && glyphs_.interval_ms() && !schedule(glyphs_.interval_ms()))
        icon = glyphs_.get(state_, dark_, pixels, false, now, collapse, edge_);
    if (!icon) {
        schedule(3000);
        return;
    }
    if (!added_ || refresh || pixels != pixels_ || data_.hIcon != icon) {
        data_.hIcon = icon;
        pixels_ = pixels;
        data_.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP | NIF_MESSAGE;
        if (refresh || !added_) {
            auto tip = tooltip_.empty() ? text("app.name") : tooltip_;
            const auto action = collapse_ >= .5 ? L"，" + text("tray.collapse") : std::wstring{};
            const auto capacity = std::size(data_.szTip) - 1;
            if (action.size() < capacity && tip.size() > capacity - action.size()) {
                tip.resize(capacity - action.size());
                if (!tip.empty() && tip.back() >= 0xd800 && tip.back() <= 0xdbff) tip.pop_back();
            }
            tip += action;
            wcsncpy_s(data_.szTip, tip.c_str(), _TRUNCATE);
        }
        if (added_ && !api_.send(NIM_MODIFY, &data_)) {
            api_.send(NIM_DELETE, &data_);
            notice_.reset();
            added_ = false;
        }
        if (!added_) {
            added_ = api_.send(NIM_ADD, &data_) != FALSE;
            data_.uVersion = NOTIFYICON_VERSION_4;
            v4_ = added_ && api_.send(NIM_SETVERSION, &data_) != FALSE;
        }
    }
    schedule(added_ ? glyphs_.interval_ms() : 3000);
}

void Tray::add(HWND hwnd, HINSTANCE) {
    if (data_.hWnd) {
        const auto prior = collapse_;
        remove();
        collapse_ = prior;
    }
    data_.cbSize = sizeof data_;
    data_.hWnd = hwnd;
    data_.uID = 1;
    data_.uCallbackMessage = kMsgTray;
    publish(true, true);
    if (added_) publish(false, true);
}

void Tray::update(const std::string& state, bool dark, const std::wstring& tooltip, bool reduce_motion) {
    if (reduce_motion) {
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof contrast;
        if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof contrast, &contrast, 0) &&
            (contrast.dwFlags & HCF_HIGHCONTRASTON)) dark = bright_text(GetSysColor(COLOR_WINDOWTEXT));
    }
    const bool refresh = dark_ != dark || tooltip_ != tooltip;
    const bool changed = refresh || state_ != state || reduced_ != reduce_motion;
    state_ = state;
    dark_ = dark;
    tooltip_ = tooltip;
    reduced_ = reduce_motion;
    publish(refresh, changed);
}

void Tray::set_collapse(double progress, UINT edge, bool reduce_motion) {
    if (!data_.hWnd) return;
    if (edge > ABE_BOTTOM) edge = ABE_BOTTOM;
    progress = std::isfinite(progress) ? motion::unit(progress) : 0;
    if (reduce_motion || reduced_ || limit_motion()) progress = progress >= .5 ? 1 : 0;
    if (collapse_ == progress && (progress == 0 || edge == edge_)) return;
    const bool refresh = (collapse_ >= .5) != (progress >= .5);
    // Locating the popup anchor already checked visibility with Explorer.
    const bool check_visibility = progress == 0 || (collapse_ == 0 && motion_clock() - visibility_checked_at_ > .2);
    collapse_ = progress;
    edge_ = edge;
    // If Explorer is down, leave the retry to the existing registration timer.
    if (added_ || !timer_interval_) publish(refresh, check_visibility);
}

void Tray::tick() {
    if (timer_interval_) publish(false, false);
}

void Tray::suspend_motion() {
    reduced_ = true;
    if (added_) publish(false, false);
    schedule(0);
}

void Tray::remove() {
    schedule(0);
    if (added_) api_.send(NIM_DELETE, &data_);
    data_ = {};
    added_ = visible_ = v4_ = false;
    collapse_ = 0;
    notice_.reset();
    last_select_ = 0;
    glyphs_.clear();
}

bool Tray::notify(const std::wstring& title, const std::wstring& message, Notice notice) {
    if (!added_ || message.empty()) return false;
    auto info = data_;
    info.uFlags = NIF_INFO;
    if (notice == Notice::connection) info.uFlags |= NIF_REALTIME;
    info.dwInfoFlags = NIIF_INFO | NIIF_RESPECT_QUIET_TIME;
    wcsncpy_s(info.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(info.szInfo, message.c_str(), _TRUNCATE);
    if (!api_.send(NIM_MODIFY, &info)) return false;
    notice_ = notice;
    notice_started_ = GetTickCount64();
    return true;
}

void Tray::clear_issue() {
    issue_delivery_ = {};
    withdraw();
}

bool Tray::Delivery::ready(std::string_view next, ULONGLONG now) {
    if (key != next) {
        key = next;
        attempts = 0;
        retry_at = 0;
    }
    return attempts < 3 && now >= retry_at;
}

bool Tray::Delivery::finish(bool accepted, ULONGLONG now) {
    if (accepted) attempts = 3;
    else retry_at = now + (++attempts == 1 ? 60000 : 300000);
    return accepted;
}

bool Tray::notice_pending() {
    // Explorer can suppress a banner without a hide callback.
    if (notice_ && GetTickCount64() - notice_started_ >= 60000) withdraw(*notice_);
    return notice_.has_value();
}

bool Tray::test_notice() {
    return !notice_ && notify(text("update.testTitle"), text("update.testBody"), Notice::test);
}

std::optional<Tray::Notice> Tray::balloon_event(UINT event) {
    if (!notice_) return {};
    const auto current = notice_;
    if (event == NIN_BALLOONSHOW || event == NIN_BALLOONUSERCLICK) {
        if (current == Notice::update) update_delivery_.finish(true, 0);
        if (event == NIN_BALLOONSHOW) return current;
    } else if (event != NIN_BALLOONHIDE && event != NIN_BALLOONTIMEOUT) return {};
    notice_.reset();
    return current;
}

std::optional<ULONGLONG> Tray::retry_delay(ULONGLONG now) const {
    if (notice_ && notice_ != Notice::update) return 60000;
    if (!update_delivery_.attempts || update_delivery_.attempts >= 3) return {};
    return update_delivery_.retry_at > now ? update_delivery_.retry_at - now : 1;
}

bool Tray::announce_update(std::string_view version, ULONGLONG now) {
    if (version.empty() || !added_ || !update_delivery_.ready(version, now)) return false;
    if (notice_ == Notice::update) withdraw(Notice::update);
    if (notice_pending()) return false;
    const auto title = win::widen(copy::format("compact.home.update", {{"version", std::string(version)}}));
    // Explorer accepting a request is not a display receipt.
    const bool queued = notify(title, text("compact.updateHint"), Notice::update);
    update_delivery_.retry_at = now + (++update_delivery_.attempts == 1 ? 60000 : 300000);
    return queued;
}

bool Tray::update_issue(const EngineSnapshot& s, const CompactStatus& status, bool enabled, bool visible, ULONGLONG now) {
    const bool eligible = added_ && enabled && !visible && !s.read_only && !s.sleeping && s.network_available &&
                          s.mode == MonitoringMode::recover && s.has_saved && s.pause_reason != HoldReason::userPaused &&
                          s.epoch == status.revision.epoch;
    if (!eligible || issue_epoch_ != s.epoch) {
        issue_epoch_ = s.epoch;
        clear_issue();
    }
    if (eligible && (s.busy || status.cancel)) return false;
    const bool automatic = s.completed_automatic_id > consumed_automatic_id_;
    if (automatic) consumed_automatic_id_ = s.completed_automatic_id;
    if (!eligible) return false;
    const auto issue = connection_issue(s, status);
    if (issue.detail.empty()) {
        clear_issue();
        return false;
    }
    if (!automatic || (last_issue_time_ && now - *last_issue_time_ < 300000) || !issue_delivery_.ready(issue.detail, now)) return false;
    if (!issue_delivery_.finish(notify(text(issue.title), text(issue.detail)), now)) return false;
    last_issue_time_ = now;
    return true;
}

void Tray::withdraw(Notice notice) {
    if (!added_ || notice_ != notice) return;
    auto info = data_;
    info.uFlags = NIF_INFO;
    info.szInfo[0] = L'\0';
    if (api_.send(NIM_MODIFY, &info)) notice_.reset();
}

bool Tray::select(UINT event) {
    if (event == NIN_POPUPOPEN || (event == WM_MOUSEMOVE && !visible_ && !reduced_ && motion_clock() - visibility_checked_at_ > .2))
        publish(false, true);
    if (event == WM_LBUTTONDOWN) last_select_ = 0;
    if (event == NIN_KEYSELECT || event == NIN_BALLOONUSERCLICK) return true;
    if (event != WM_LBUTTONUP && event != NIN_SELECT) return false;
    // Explorer can send both callbacks for one physical click.
    const ULONGLONG now = GetTickCount64();
    if (last_select_ && last_select_ != event && now - select_at_ < 250) {
        last_select_ = 0;
        return false;
    }
    last_select_ = event;
    select_at_ = now;
    return true;
}

bool Tray::accepts(UINT command, const EngineSnapshot& s) const {
    if (command == kCmdLogin) return false;
    if (menu_snapshot_)
        return command == menu_command_ && valid_selection(command, *menu_snapshot_, s, motion_clock() - menu_started_);
    return command != kCmdPause && command != kCmdResume && enabled(command, s);
}

bool Tray::valid_selection(UINT command, const EngineSnapshot& shown, const EngineSnapshot& s, double age) {
    if (!enabled(command, shown) || !enabled(command, s)) return false;
    if (command == kCmdCheck || command == kCmdFull)
        return shown.epoch == s.epoch && shown.authentication_route == s.authentication_route &&
               shown.network_available == s.network_available && shown.area == s.area &&
               shown.mode == s.mode && shown.probe_mode == s.probe_mode;
    if (command != kCmdLogin && command != kCmdPause && command != kCmdResume) return true;
    if (!std::isfinite(age) || age < 0 || age >= 300 || shown.epoch != s.epoch || shown.generation != s.generation ||
        shown.area != s.area || shown.mode != s.mode || shown.pause_reason != s.pause_reason ||
        shown.recovery_repaired != s.recovery_repaired) return false;
    if (command == kCmdPause) return true;
    return shown.discovery_revision == s.discovery_revision && shown.unsaved_changes == s.unsaved_changes &&
           shown.has_saved == s.has_saved && shown.draft_complete == s.draft_complete &&
           shown.trusted == s.trusted && shown.remembered == s.remembered && shown.authentication_route == s.authentication_route &&
           shown.required_campus_verification == s.required_campus_verification && shown.memory_level == s.memory_level &&
           shown.current_attempt_at == s.current_attempt_at && shown.status == s.status && shown.online == s.online;
}

Tray::LoginRequest Tray::show_menu(HWND hwnd, const EngineSnapshot& s, int x, int y, bool history, bool network) {
    return menu(hwnd, s, x, y, Menu::tray, history, network);
}

Tray::LoginRequest Tray::show_more(HWND hwnd, const EngineSnapshot& s, int x, int y, bool history, bool network) {
    return menu(hwnd, s, x, y, Menu::panel, history, network);
}

void Tray::show_checks(HWND hwnd, const EngineSnapshot& s, int x, int y) {
    (void)menu(hwnd, s, x, y, Menu::checks, false, false);
}

UINT TrayApi::track_popup(HMENU list, UINT flags, int x, int y, HWND hwnd) {
    SetForegroundWindow(hwnd);
    return popup_menu(hwnd, list, flags, {x, y});
}

void Tray::dispatch_menu_command(HWND hwnd, UINT command) {
    // The panel's More action must unwind before the host checks for unfinished work.
    if (command == kCmdQuit) PostMessageW(hwnd, WM_COMMAND, command, 0);
    else SendMessageW(hwnd, WM_COMMAND, command, 0);
}

Tray::LoginRequest Tray::menu(HWND hwnd, const EngineSnapshot& s, int x, int y, Menu kind, bool history, bool network) {
    if (menu_open_ || !IsWindowEnabled(hwnd) || !app_) return {};
    const auto shown = compact_status(*app_, s, status::present(status::input_from(s)));
    const auto websites = website_scope(*app_);
    HMENU list = CreatePopupMenu();
    if (!list) return {};
    const auto append = [&](UINT command, std::string_view label, const wchar_t* keys = L"", bool checked = false) {
        const bool check = command == kCmdCheck || command == kCmdFull;
        const bool active = (!check || s.network_available) && enabled(command, s) && available(command, shown);
        const UINT flags = MF_STRING | (active ? MF_ENABLED : MF_GRAYED) |
                           (checked ? MF_CHECKED : 0);
        auto title = text(label);
        if (command == kCmdUpdates && !update_version_.empty())
            title = win::widen(copy::format("compact.home.update", {{"version", update_version_}}));
        title += keys;
        AppendMenuW(list, flags, command, title.c_str());
        constexpr std::pair<UINT, const char*> glyphs[]{
            {kCmdOpen, "f.show"}, {kCmdCheck, "f.redo"}, {kCmdFull, "f.gauge"}, {kCmdLogin, "f.key"}, {kCmdHistory, "f.hist"}, {kCmdDetails, "f.line"},
            {kCmdSettings, "f.gear"}, {kCmdHelp, "f.help"}, {kCmdUpdates, "f.dl"}, {kCmdAbout, "f.info"}, {kCmdQuit, "f.exit"}};
        for (const auto& [id, name] : glyphs) if (id == command) set_menu_glyph(list, command, name);
    };
    const bool more = kind != Menu::tray;
    if (!more && (!IsWindowVisible(hwnd) || IsIconic(hwnd))) {
        append(kCmdOpen, "tray.showWindow");
        AppendMenuW(list, MF_SEPARATOR, 0, nullptr);
    }
    const bool both = kind == Menu::checks;
    const bool shifted = !both && api_.key_state(VK_SHIFT) < 0;
    if (!shifted) append(kCmdCheck, "compact.state.check", L"\tCtrl+R");
    if (both || shifted) append(kCmdFull, "compact.state.complete", L"\tCtrl+Shift+R");
    if (!both) {
        append(kCmdLogin, "tray.login", L"\tCtrl+L");
        AppendMenuW(list, MF_SEPARATOR, 0, nullptr);
        append(kCmdHistory, "tray.history", L"\tCtrl+Y", history);
        append(kCmdDetails, "connection.tile.network", L"\tCtrl+I", network);
        AppendMenuW(list, MF_SEPARATOR, 0, nullptr);
        append(kCmdSettings, "tray.openSettings", L"\tCtrl+,");
        append(kCmdHelp, "help.title");
        append(kCmdUpdates, "tray.checkUpdates");
        append(kCmdAbout, "about.title");
        AppendMenuW(list, MF_SEPARATOR, 0, nullptr);
        append(kCmdQuit, "tray.quit");
    }

    menu_open_ = true;
    menu_started_ = motion_clock();
    const UINT flags = TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON |
                       (more || GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN) |
                       (more ? TPM_TOPALIGN : TPM_BOTTOMALIGN);
    UINT command = api_.track(list, flags, x, y, hwnd);
    if (command && (GetMenuState(list, command, MF_BYCOMMAND) & (MF_DISABLED | MF_GRAYED))) command = 0;
    DestroyMenu(list);
    menu_open_ = false;
    if (!IsWindow(hwnd)) return {};
    PostMessageW(hwnd, WM_NULL, 0, 0);
    if (command) {
        if (command == kCmdLogin || command == kCmdResume || command == kCmdCheck || command == kCmdFull) {
            auto current = app_->snapshot();
            const auto status_now = compact_status(*app_, current, status::present(status::input_from(current)));
            if (!available(command, shown) || !available(command, status_now) || status_now.revision != shown.revision) return {};
            if (command == kCmdLogin || command == kCmdResume) {
                if (status_now.checked_at != shown.checked_at) return {};
            } else if ((command == kCmdFull || s.probe_mode == ProbeMode::complete) && websites != website_scope(*app_)) return {};
            if (command == kCmdLogin) {
                current.busy = current.busy || app_->system_connectivity_running() || app_->wifi_searching();
                if (!IsWindowEnabled(hwnd) || !valid_selection(command, s, current, motion_clock() - menu_started_)) return {};
                return more ? AppController::LoginOrigin::panel : AppController::LoginOrigin::tray;
            }
        }
        menu_command_ = command;
        menu_snapshot_ = &s;
        dispatch_menu_command(hwnd, command);
        menu_snapshot_ = nullptr;
        menu_command_ = 0;
    } else if (!more && added_ && !IsWindowVisible(hwnd)) {
        api_.send(NIM_SETFOCUS, &data_);
    }
    return {};
}

}  // namespace szu::app
