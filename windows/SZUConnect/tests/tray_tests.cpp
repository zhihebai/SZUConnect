#include "tray.hpp"
#include "compact_home.hpp"
#include "compact_motion.hpp"
#include "compact_status.hpp"
#include "manual_network_refresh_runtime_tests.hpp"
#include "shared_copy.hpp"
#include <objbase.h>

#include <cmath>
#include <cstdio>
#include <limits>
#include <optional>
#include <string>
#include <vector>

using namespace szu;
using namespace szu::app;

namespace {
int checks = 0, failures = 0;
void expect(bool result, const char* name) {
    ++checks;
    if (!result) { ++failures; std::fprintf(stderr, "%s\n", name); }
}

EngineSnapshot ready() {
    EngineSnapshot s;
    s.network_available = true;
    s.mode = MonitoringMode::recover;
    s.has_saved = true;
    s.generation = 8;
    s.remembered = true;
    s.trusted = true;
    s.required_campus_verification = Discovery::confirmed;
    s.status = EngineStatus::offline;
    return s;
}

LRESULT CALLBACK command_receiver(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message != WM_COMMAND) return DefWindowProcW(hwnd, message, wparam, lparam);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(wparam));
    return 0;
}

void menu_dispatch() {
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SZUConnect.TrayCommandTest";
    wc.lpfnWndProc = command_receiver;
    expect(RegisterClassW(&wc) != 0, "register command receiver");
    const auto hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE,
                                      nullptr, wc.hInstance, nullptr);
    expect(hwnd != nullptr, "create message-only receiver");
    if (hwnd) {
        Tray::dispatch_menu_command(hwnd, kCmdResume);
        expect(GetWindowLongPtrW(hwnd, GWLP_USERDATA) == kCmdResume, "resume uses live menu snapshot");
        Tray::dispatch_menu_command(hwnd, kCmdQuit);
        expect(GetWindowLongPtrW(hwnd, GWLP_USERDATA) == kCmdResume, "quit waits for menu action to unwind");
        MSG msg{};
        const bool queued = PeekMessageW(&msg, hwnd, WM_COMMAND, WM_COMMAND, PM_REMOVE) != FALSE;
        expect(queued && msg.wParam == 40006 && msg.lParam == 0, "quit returns to host command handler");
        if (queued) DispatchMessageW(&msg);
        expect(GetWindowLongPtrW(hwnd, GWLP_USERDATA) == kCmdQuit, "deferred quit delivered");
        expect(!PeekMessageW(&msg, hwnd, WM_COMMAND, WM_COMMAND, PM_REMOVE), "no duplicate quit");
        DestroyWindow(hwnd);
    }
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
}

UINT select_login(HMENU list, UINT flags, int, int, HWND) {
    const auto item = GetMenuState(list, kCmdLogin, MF_BYCOMMAND);
    expect((flags & TPM_RETURNCMD) && (flags & TPM_NONOTIFY) && !(item & (MF_GRAYED | MF_DISABLED)),
           "real menu contains a selectable synchronous login");
    return kCmdLogin;
}

bool full_modifier = false;
SHORT WINAPI menu_key_state(int key) {
    return key == VK_SHIFT && full_modifier ? static_cast<SHORT>(-1) : 0;
}

UINT inspect_actions(HMENU list, UINT, int, int, HWND) {
    const auto present = [&](UINT id) { return GetMenuState(list, id, MF_BYCOMMAND) != static_cast<UINT>(-1); };
    if (GetMenuItemCount(list) == 2) {
        expect(GetMenuItemID(list, 0) == kCmdCheck && GetMenuItemID(list, 1) == kCmdFull,
               "context menu on the timestamp offers only two checks");
        for (const auto id : {kCmdCheck, kCmdFull})
            expect(((GetMenuState(list, id, MF_BYCOMMAND) & MF_GRAYED) != 0) == full_modifier,
                   "both timestamp checks are disabled without a physical connection");
        return 0;
    }
    const bool hidden = present(kCmdOpen);
    std::vector<UINT> order{full_modifier ? kCmdFull : kCmdCheck, kCmdLogin, 0, kCmdHistory, kCmdDetails,
        0, kCmdSettings, kCmdHelp, kCmdUpdates, kCmdAbout, 0, kCmdQuit};
    if (hidden) order.insert(order.begin(), {kCmdOpen, 0});
    expect(GetMenuItemCount(list) == static_cast<int>(order.size()), "panel has two top actions");
    for (UINT i = 0; i < order.size(); ++i)
        expect(order[i] ? GetMenuItemID(list, i) == order[i] : (GetMenuState(list, i, MF_BYPOSITION) & MF_SEPARATOR) != 0,
               "panel menu command order and groups");
    const auto title = [&](UINT command) {
        wchar_t value[128]{};
        GetMenuStringW(list, command, value, 128, MF_BYCOMMAND);
        return std::wstring(value);
    };
    expect(title(full_modifier ? kCmdFull : kCmdCheck) == (full_modifier ? L"完整检测\tCtrl+Shift+R" : L"检测\tCtrl+R"),
           "single check action advertises its own shortcut");
    expect(title(kCmdLogin) == L"登录校园网\tCtrl+L" && title(kCmdHistory) == L"历史记录\tCtrl+Y" &&
           title(kCmdDetails) == L"网络详情\tCtrl+I" && title(kCmdSettings) == L"设置…\tCtrl+," &&
           title(kCmdUpdates) == (full_modifier ? L"发现新版本 2.0.1" : L"检查更新…"), "menu copy and shortcuts");
    expect(!present(kCmdPause) && !present(kCmdResume) && !present(full_modifier ? kCmdCheck : kCmdFull),
           "panel has no duplicate controls");
    expect(((GetMenuState(list, kCmdHistory, MF_BYCOMMAND) & MF_CHECKED) != 0) != hidden &&
           !(GetMenuState(list, kCmdDetails, MF_BYCOMMAND) & MF_CHECKED), "panel preserves expanded flags");
    return 0;
}

void login_ownership() {
    using Origin = AppController::LoginOrigin;
    struct Offline final : manualnetworkruntime::Fake {
        std::optional<ConnectivityReport> system_connectivity(ProbeMode mode, const CancelToken&) override {
            auto report = ConnectivityReport::simple(false, false);
            report.mode = mode;
            return report;
        }
    };
    const auto hwnd = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    expect(hwnd != nullptr, "isolated login menu owner");
    if (!hwnd) return;
    for (const bool partial : {false, true}) for (const std::string source : {"direct", "more", "tray"}) {
        std::unique_ptr<manualnetworkruntime::Fake> services;
        if (partial) {
            auto preflight = std::make_unique<manualnetworkruntime::PreflightFake>();
            preflight->partial = true;
            services = std::move(preflight);
        } else services = std::make_unique<Offline>();
        auto* fake = services.get();
        AppController app(nullptr, RuntimeMode::normal, std::move(services));
        app.start();
        app.check_complete();
        manualnetworkruntime::drain(app, [&] {
            return !app.worker_active() && app.last_checked() && app.system_checked_at() && !app.system_connectivity_running();
        });
        const auto state = app.snapshot();
        const auto shown = compact_status(app, state, status::present(status::input_from(state)));
        expect(shown.offers("login") && compact_can_login_once(state, shown) && !fake->attempts,
               "fixture offers explicit login before a new capture");
        UiState ui;
        ui.compact = true;
        ViewContext context{app, ui, hwnd, [] {}, [](const std::string&) {}, [] {}, [](const std::string&) {}};
        TrayApi api;
        api.key_state = menu_key_state;
        if (!partial && source == "direct") {
            api.track = inspect_actions;
            Tray menus(api);
            menus.bind(app);
            for (bool shifted : {false, true}) {
                auto sample = ready();
                full_modifier = shifted;
                menus.set_update_version(shifted ? "2.0.1" : "");
                (void)menus.show_more(hwnd, sample, 0, 0, true, false);
                (void)menus.show_menu(hwnd, sample, 0, 0);
                sample.network_available = !shifted;
                menus.show_checks(hwnd, sample, 0, 0);
            }
            full_modifier = false;
        }
        api.track = select_login;
        Tray tray(api);
        tray.bind(app);
        auto stale = state;
        ++stale.epoch;
        expect(!tray.show_more(hwnd, stale, 0, 0, false, false) && !tray.show_menu(hwnd, stale, 0, 0) &&
               !tray.accepts(kCmdLogin, state), "stale or injected login never claims the command");
        const auto probes = fake->probes.load();
        const auto captures = fake->captures.load();
        const bool from_tray = source == "tray";
        fake->block_next = true;
        if (source == "direct") compact_login(context);
        else {
            const auto origin = from_tray ? tray.show_menu(hwnd, state, 0, 0) : tray.show_more(hwnd, state, 0, 0, false, false);
            expect(origin == (from_tray ? Origin::tray : Origin::panel) && !tray.accepts(kCmdLogin, state),
                   "only the right-click menu yields tray ownership, with no replayable command");
            if (origin) compact_login(context, *origin);
        }
        wifiruntime::wait_for([&] { return fake->capture_waiting.load(); });
        const bool blocked = fake->capture_waiting && !fake->attempts && fake->probes == probes;
        const bool cancelled = app.cancel_pending_panel_login();
        fake->release_capture();
        manualnetworkruntime::drain(app, [&] {
            return !app.worker_active() && fake->captures_completed > captures && !app.system_connectivity_running();
        });
        app.shutdown();
        expect(blocked && cancelled != from_tray && !fake->capture_timed_out &&
               fake->captures == captures + 1 && fake->attempts == (from_tray ? 1 : 0) &&
               (from_tray || fake->probes == probes),
               "panel closure withdraws direct and More logins, leaving one tray request");
        expect(!fake->evidence().network_calls && !fake->evidence().vault_accesses &&
               !fake->evidence().production_storage_accesses && !fake->evidence().fake_wifi_calls,
               "login ownership uses only fake services");
    }
    DestroyWindow(hwnd);
}

void menu_changes() {
    const auto s = ready();
    const auto changed = [&](auto edit, const char* label) {
        auto updated = s;
        edit(updated);
        expect(!Tray::valid_selection(kCmdLogin, s, updated, 2), label);
        expect(!Tray::valid_selection(kCmdLogin, updated, s, 2), label);
    };
    expect(Tray::valid_selection(kCmdLogin, s, s, 1), "unchanged manual login");
    expect(Tray::login(s) == Tray::Login::connect, "saved account");
    auto form = s;
    form.has_saved = false;
    form.generation.reset();
    expect(Tray::login(form) == Tray::Login::form && Tray::valid_selection(kCmdLogin, form, form, 1), "new account opens form");
    form = s;
    form.unsaved_changes = true;
    form.draft_complete = true;
    expect(Tray::login(form) == Tray::Login::form, "draft stays in form");
    form.read_only = true;
    expect(Tray::login(form) == Tray::Login::unavailable, "no form from observe-only tray");
    form = s;
    form.holds.emplace_back();
    expect(Tray::login(form) == Tray::Login::unavailable, "scoped protection reaches tray");
    changed([](auto& a) { ++a.epoch; }, "network changed");
    changed([](auto& a) { ++a.discovery_revision; }, "discovery changed");
    changed([](auto& a) { a.generation = 9; }, "saved account changed");
    changed([](auto& a) { a.trusted = false; }, "trust changed");
    changed([](auto& a) { a.remembered = false; }, "memory revoked");
    changed([](auto& a) { a.area = CampusArea::teaching; }, "area changed");
    changed([](auto& a) { a.current_attempt_at = 42; }, "another attempt");
    changed([](auto& a) { a.required_campus_verification = Discovery::unconfirmed; }, "verification changed");
    changed([](auto& a) { a.mode = MonitoringMode::observe; }, "check only");
    changed([](auto& a) { a.read_only = true; }, "read only");
    changed([](auto& a) { a.has_saved = false; a.draft_complete = true; }, "unsaved credentials");
    changed([](auto& a) { a.unsaved_changes = true; }, "draft edits");
    changed([](auto& a) { a.network_available = false; }, "link lost");
    changed([](auto& a) { a.busy = true; }, "busy");
    changed([](auto& a) { a.sleeping = true; }, "suspended");
    changed([](auto& a) { a.cooldown_remaining = 0.25; }, "cooldown");
    changed([](auto& a) { a.paused = true; }, "paused");
    changed([](auto& a) { a.conflicting_campus_hints = true; }, "campus conflict");
    changed([](auto& a) { a.needs_selection = true; }, "unresolved area");
    changed([](auto& a) { a.recovery_write_failed = true; }, "journal unavailable");
    {
        auto repaired = s;
        repaired.draft_complete = true;
        repaired.recovery_repaired = true;
        repaired.paused = true;
        repaired.pause_reason = HoldReason::security;
        repaired.holds.push_back({HoldReason::security, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::global, {}});
        repaired.cooldown_remaining = 1;
        expect(Tray::login(repaired) == Tray::Login::unavailable, "repair delay applies to tray");
        repaired.cooldown_remaining.reset();
        expect(Tray::login(repaired) == Tray::Login::connect && !Tray::valid_selection(kCmdLogin, s, repaired, 1),
               "repaired journal accepts only a fresh explicit login selection");
        repaired.holds.push_back({HoldReason::userPaused, std::nullopt, std::nullopt, std::nullopt, HoldOrigin::user, {}});
        expect(Tray::login(repaired) == Tray::Login::unavailable, "a separate pause survives repair");
    }
    changed([](auto& a) { a.status = EngineStatus::security; }, "security failure");
    changed([](auto& a) { a.status = EngineStatus::rejected; }, "credential rejection");
    changed([](auto& a) { a.status = EngineStatus::uncertain; }, "unknown submission outcome");
    changed([](auto& a) { a.auto_login = AutoLoginState::limited; }, "limited area");
    for (auto age : {-1., 300., 990., std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
        expect(!Tray::valid_selection(kCmdLogin, s, s, age), "expired selection");
    for (auto cmd : {kCmdCheck, kCmdFull}) {
        auto next = s;
        expect(Tray::valid_selection(cmd, s, next, 3600), "probe stays usable while menu is open");
        ++next.epoch;
        expect(!Tray::valid_selection(cmd, s, next, 1), "reject changed probe path");
        next = s;
        next.probe_mode = ProbeMode::complete;
        expect(!Tray::valid_selection(cmd, s, next, 1), "reject changed probe scope");
        next = s;
        next.area = CampusArea::teaching;
        expect(!Tray::valid_selection(cmd, s, next, 1), "reject changed campus area");
        next = s;
        next.mode = MonitoringMode::observe;
        expect(!Tray::valid_selection(cmd, s, next, 1), "reject changed monitoring mode");
        next = s;
        next.network_available = false;
        expect(!Tray::valid_selection(cmd, s, next, 1), "reject detached physical network");
        next = s;
        next.read_only = true;
        expect(Tray::valid_selection(cmd, s, next, 1), "read only probe");
        next.busy = true;
        expect(!Tray::valid_selection(cmd, s, next, 1), "busy probe");
        next.sleeping = true;
        next.busy = false;
        expect(!Tray::valid_selection(cmd, s, next, 1), "suspended probe");
    }
}

void pause_and_resume() {
    auto s = ready();
    expect(Tray::valid_selection(kCmdPause, s, s, 1), "pause");
    expect(!Tray::valid_selection(kCmdResume, s, s, 1), "no pause");
    s.paused = true;
    s.pause_reason = HoldReason::userPaused;
    Hold manual;
    manual.reason = HoldReason::userPaused;
    manual.origin = HoldOrigin::user;
    s.holds.emplace_back(manual);
    expect(Tray::valid_selection(kCmdResume, s, s, 1), "user resume");
    expect(!Tray::valid_selection(kCmdPause, s, s, 1), "already paused");
    for (auto reason : {HoldReason::uncertain, HoldReason::security, HoldReason::credentials}) {
        auto secondary = s;
        Hold extra;
        extra.reason = reason;
        secondary.holds.emplace_back(extra);
        expect(!Tray::valid_selection(kCmdResume, s, secondary, 1), "user pause plus protected hold");
        secondary.pause_reason = reason;
        expect(!Tray::valid_selection(kCmdResume, secondary, secondary, 1), "protected hold");
    }
    auto next = s;
    next.submission_pending = true;
    expect(!Tray::valid_selection(kCmdResume, s, next, 1), "unsettled submission blocks user resume");
    next = s;
    next.unsaved_changes = true;
    expect(!Tray::valid_selection(kCmdResume, s, next, 1), "pending account edit blocks user resume");
    next = s;
    next.holds.front().origin = HoldOrigin::global;
    expect(!Tray::valid_selection(kCmdResume, s, next, 1), "resume requires the user as the origin");
    next = s;
    next.holds.clear();
    expect(!Tray::valid_selection(kCmdResume, s, next, 1), "missing pause record cannot be released");
    next = s;
    next.epoch++;
    expect(!Tray::valid_selection(kCmdResume, s, next, 1), "new attachment");
    expect(!Tray::valid_selection(kCmdResume, s, s, 300), "expired resume");
}

void events() {
    static_assert(kCmdQuit == 40006 && kCmdLogin == 40003);
    Tray tray;
    const auto s = ready();
    expect(!tray.ready() && !tray.menu_open(), "no shell connection");
    expect(!tray.accepts(0, s), "unknown command");
    expect(tray.accepts(40006, s), "installer quit id");
    auto observed = s;
    observed.read_only = true;
    expect(!tray.accepts(kCmdUpdates, observed), "read-only menu disables updates");
    for (auto cmd : {kCmdLogin, kCmdPause, kCmdResume})
        expect(!tray.accepts(cmd, s), "no interactive menu selection");
    expect(!tray.select(WM_LBUTTONDOWN), "press");
    expect(tray.select(WM_LBUTTONUP) && !tray.select(NIN_SELECT), "mouse up + select toggles once");
    expect(!tray.select(WM_LBUTTONDOWN), "new press");
    expect(tray.select(NIN_SELECT) && !tray.select(WM_LBUTTONUP), "select + mouse up toggles once");
    expect(tray.select(NIN_KEYSELECT), "keyboard");
    expect(!tray.select(WM_CONTEXTMENU) && !tray.select(WM_RBUTTONUP), "right click");
    expect(tray.select(NIN_BALLOONUSERCLICK), "notification");
    expect(!tray.select(WM_MOUSEMOVE), "pointer hover");
    for (auto key : {"compact.state.complete", "tray.history", "tray.checkUpdates", "tray.unsavedExit", "tray.busyExit",
                     "tray.showWindow", "compact.state.check", "tray.login", "tray.openSettings", "tray.panelTooltip", "tray.quit",
                     "connection.tile.network", "nav.settings", "help.title", "about.title",
                     "compact.home.resumeDetail", "compact.home.resume"})
        expect(copy::contains(key), key);
}

struct Shell {
    int icons = 0, attempts = 0, modifications = 0, messages = 0, withdrawals = 0, version_requests = 0, requests = 0;
    int denied_frames = 0, denied_retries = 0, bounds_queries = 0;
    bool online = false, visible = true, v4 = true, accept = true, realtime = false;
    HWND window = nullptr;
    HICON current = nullptr;
    UINT icon_id = 0;
    std::wstring tip, title, body;
} shell;

UINT_PTR WINAPI deny_timer(HWND window, UINT_PTR id, UINT ms, TIMERPROC callback) {
    expect(window == shell.window && id == Tray::timer && !callback, "timer targets isolated host");
    expect(ms == motion::frame_interval_ms || ms == 3000, "animation and registration cadence");
    if (ms == 3000) ++shell.denied_retries;
    else ++shell.denied_frames;
    return 0;
}

BOOL WINAPI fake_notify(DWORD action, PNOTIFYICONDATAW icon) {
    expect(icon && icon->hWnd == shell.window && icon->uID == 1, "stable notification identity");
    if (!shell.online) return FALSE;
    if ((action == NIM_ADD || action == NIM_MODIFY) && (icon->uFlags & NIF_ICON)) shell.current = icon->hIcon;
    if ((action == NIM_ADD || action == NIM_MODIFY) && (icon->uFlags & NIF_TIP)) shell.tip = icon->szTip;
    if (action == NIM_ADD) {
        ++shell.attempts;
        if (!shell.accept) return FALSE;
        expect(++shell.icons == 1, "only one registered icon");
        shell.icon_id = icon->uID;
        expect(icon->hIcon && icon->szTip[0] && (icon->uFlags & NIF_MESSAGE), "first frame and tooltip");
    } else if (action == NIM_SETVERSION) {
        ++shell.version_requests;
        expect(icon->uVersion == NOTIFYICON_VERSION_4, "request callback v4");
        return shell.v4;
    } else if (action == NIM_MODIFY) {
        if ((icon->uFlags & NIF_INFO) && icon->szInfo[0]) ++shell.requests;
        if (!shell.icons || !shell.accept) return FALSE;
        if (icon->uFlags & NIF_INFO) {
            if (icon->szInfo[0]) {
                ++shell.messages;
                shell.title = icon->szInfoTitle;
                shell.body = icon->szInfo;
                shell.realtime = (icon->uFlags & NIF_REALTIME) != 0;
                expect(icon->dwInfoFlags & NIIF_RESPECT_QUIET_TIME, "respect quiet time");
            } else ++shell.withdrawals;
        } else ++shell.modifications;
    } else if (action == NIM_DELETE) {
        if (!shell.icons) return FALSE;
        --shell.icons;
    }
    return TRUE;
}

HRESULT WINAPI fake_rect(const NOTIFYICONIDENTIFIER* icon, RECT* area) {
    expect(icon->hWnd == shell.window && icon->uID == shell.icon_id, "query registered icon only");
    ++shell.bounds_queries;
    if (!shell.visible) return E_FAIL;
    *area = {10, 10, 34, 34};
    return S_OK;
}

#include "tray_collapse_tests.hpp"

void completion_source() {
    struct Service final : ConnectionService {
        ConnectionEngine* active = nullptr;
        ConnectivityReport probe(ProbeMode, const CancelToken&) override {
            if (active) active->cancel();
            return {};
        }
        CampusDiscovery discover(CampusArea, const CancelToken&) override { return {}; }
        LoginAttempt attempt(const Credentials&, CampusArea, const CancelToken&) override {
            expect(false, "no authentication");
            return {};
        }
    } service;
    ConnectionEngine engine(service, {});
    engine.configure(MonitoringMode::recover, CampusArea::automatic, ProbeMode::quick, std::nullopt);
    PathSnapshot path;
    path.usable = true;
    path.identity = "fixture-1";
    engine.receive_path(path);
    expect(engine.automatic_round(), "admit first probe");
    const auto id = engine.snapshot().completed_automatic_id;
    expect(id != 0 && !engine.snapshot().busy, "completion survives coalesced UI changes");
    expect(engine.check() && !engine.snapshot().completed_automatic_id, "manual check supersedes automatic result");
    service.active = &engine;
    expect(engine.automatic_round() && !engine.snapshot().completed_automatic_id, "cancelled round has no event");
    service.active = nullptr;
    expect(engine.automatic_round() && engine.snapshot().completed_automatic_id > id, "new automatic operation id");
    path.identity = "fixture-2";
    engine.receive_path(path);
    expect(!engine.snapshot().completed_automatic_id, "new path invalidates last result");
    engine.set_mode(MonitoringMode::observe);
    expect(engine.automatic_round() && !engine.snapshot().completed_automatic_id, "observation is silent");
}

void automatic_notices(Tray& tray) {
    auto s = ready();
    s.saved_account_hint = "private-account";
    CompactStatus status;
    status.network = L"private-network";
    status.subtitle = L"private-response";
    status.headline = "private-response";
    status.revision.epoch = s.epoch;
    status.actions = {{"update", "private-action"}};
    std::uint64_t operation_id = 0;
    const auto cycle = [&](ULONGLONG now, bool enabled = true, bool visible = false,
                           OperationKind kind = OperationKind::automatic) {
        s.completed_automatic_id = 0;
        s.busy = true;
        s.busy_kind = kind;
        expect(!tray.update_issue(s, status, enabled, visible, now), "never notify during work");
        s.busy = false;
        s.busy_kind.reset();
        if (kind == OperationKind::automatic) s.completed_automatic_id = ++operation_id;
        return tray.update_issue(s, status, enabled, visible, now);
    };
    const int initial = shell.messages;
    expect(!tray.update_issue(s, status, true, false, 0), "stale display on startup");
    expect(!cycle(1, false) && !cycle(2, true, true), "disabled and foreground");
    expect(!cycle(3, true, false, OperationKind::manual), "manual action");
    s.read_only = true;
    expect(!cycle(4), "observe-only status");
    s.read_only = false;
    s.pause_reason = HoldReason::userPaused;
    expect(!cycle(5), "user pause");
    s.pause_reason.reset();
    s.sleeping = true;
    expect(!cycle(6), "sleeping");
    s.sleeping = false;
    s.busy = true;
    s.busy_kind = OperationKind::automatic;
    tray.update_issue(s, status, true, false, 6);
    expect(!cycle(6, true, false, OperationKind::manual), "manual takeover drops pending reminder");
    expect(cycle(8) && shell.messages == initial + 1, "successful background reminder");
    expect(shell.body == L"请核对校园账号、密码和登录入口" && shell.title == L"登录被拒绝",
           "only public copy leaves app");
    expect(!cycle(9), "duplicate issue during throttle");
    status.actions = {{"teaching", "area"}};
    expect(!cycle(300007) && cycle(300008) && shell.title == L"选择登录入口" && shell.body == L"两个入口都可用，请选择一个",
           "five minute cooldown");
    expect(!cycle(600008), "duplicate unresolved issue after throttle");
    const int removed = shell.withdrawals;
    expect(!tray.update_issue(s, status, true, true, 600009) && shell.withdrawals == removed + 1,
           "open panel withdraws reminder");
    expect(!tray.update_issue(s, status, true, false, 600010), "closing does not rearm stale result");
    expect(cycle(600011), "new round after foreground");
    ++s.epoch;
    status.revision.epoch = s.epoch;
    expect(!tray.update_issue(s, status, true, false, 600012) && shell.withdrawals == removed + 2,
           "changed network withdraws reminder");
    expect(!cycle(600013), "network change preserves throttle");
    s.busy = true;
    s.busy_kind = OperationKind::automatic;
    tray.update_issue(s, status, true, false, 900011);
    ++s.epoch;
    s.busy = false;
    s.busy_kind.reset();
    expect(!tray.update_issue(s, status, true, false, 900012), "discard stale network reading");
    status.revision.epoch = s.epoch;
    expect(!tray.update_issue(s, status, true, false, 900013), "old round not reused");
    status.actions = {{"check", "check"}};
    expect(!cycle(900014), "transient and passive statuses stay silent");
    status.actions = {{"proxyAssistant", "direct"}};
    expect(cycle(900015) && shell.title == L"无法识别校园网" && shell.body == L"请检查校园直连规则", "direct setup issue");
    status.actions.clear();
    expect(!tray.update_issue(s, status, true, false, 900016) && shell.withdrawals == removed + 3,
           "resolved issue withdrawn");
    status.actions = {{"complete", "full"}};
    status.tone = "danger";
    expect(!cycle(1200015), "an unrelated danger tone must not trigger a certificate notification");
    status.headline = "compact.state.stopped";
    expect(cycle(1200015) && shell.body == win::widen(copy::text("compact.state.security")) &&
           shell.title == L"已停止登录", "security issue");
    status.tone.clear();
    status.headline = "compact.state.uncertain";
    expect(cycle(1500015) && shell.body == L"先做一次完整检测" &&
           shell.title == L"登录结果未知", "uncertain outcome");
    status.headline = "compact.state.offline";
    status.actions = {{"login", "login"}};
    expect(!cycle(1800015), "a manual login action alone is not a new automatic failure");
    status.headline = "compact.state.service";
    status.actions = {{"verify", "verify"}};
    s.status = EngineStatus::unavailable;
    expect(cycle(1800015) && shell.title == L"校园网没有响应" && shell.body == L"账号未提交", "campus service unavailable");
    expect(!tray.announce_update("1.3.0", 1800015), "update banner does not replace an active login reminder");
    expect(!tray.update_issue(s, status, false, false, 1800016) && shell.withdrawals == removed + 5,
           "notification preference change withdraws reminder");
    const int before = shell.requests;
    shell.accept = false;
    expect(!cycle(2100015) && shell.requests == before + 1, "shell refuses connection notice");
    shell.accept = true;
    expect(!cycle(2160014) && shell.requests == before + 1, "no rapid retry after refusal");
    expect(cycle(2160015) && shell.requests == before + 2, "later automatic retry can succeed");
    tray.clear_issue();
    s.completed_automatic_id = ++operation_id;
    expect(tray.update_issue(s, status, true, false, 2460015), "idle-only automatic failure not lost");
    tray.clear_issue();
    expect(!tray.update_issue(s, status, true, false, 2760015), "same completion consumed once");
    s.completed_automatic_id = ++operation_id;
    expect(!tray.update_issue(s, status, true, true, 2760016) &&
           !tray.update_issue(s, status, true, false, 2760017), "visible completion never replays after hide");
    s.completed_automatic_id = ++operation_id;
    expect(!tray.update_issue(s, status, false, false, 2760018) &&
           !tray.update_issue(s, status, true, false, 2760019), "muted completion never replays");
    s.completed_automatic_id = ++operation_id;
    status.cancel = true;
    expect(!tray.update_issue(s, status, true, false, 2760020), "await final connectivity state");
    status.cancel = false;
    expect(tray.update_issue(s, status, true, false, 2760021), "completion survives system probe");
    tray.clear_issue();
    s.status = EngineStatus::offline;
    const int before_partial = shell.requests;
    status.headline = "compact.state.online";
    status.actions = {{"login", "action.partialLogin"}};
    expect(!cycle(3060021) && shell.requests == before_partial,
           "a partial public probe only offers an optional preflight while online");
    status.headline = "compact.state.offline";
    status.actions = {{"login", "compact.state.login"}};
    expect(!cycle(3060022) && shell.requests == before_partial, "manual login is not an automatic failure");
    status.actions = {{"update", "update"}};
    expect(cycle(3060023) && shell.requests == before_partial + 1,
           "an explicit account rejection still notifies after a partial probe");
    const int prior_withdrawals = shell.withdrawals;
    status.headline = "compact.state.online";
    status.actions = {{"login", "action.partialLogin"}};
    expect(!cycle(3360022) && shell.requests == before_partial + 1 && shell.withdrawals == prior_withdrawals + 1,
           "a usable connection with a partial probe withdraws the obsolete login reminder");
    status.headline = "compact.state.offline";
    status.actions = {{"loginForm", "compact.state.loginForm"}};
    expect(!cycle(3360023) && shell.requests == before_partial + 1, "an unfilled account form is not a failed login");
    tray.clear_issue();
    const int before_tls = shell.requests;
    status.actions = {{"verify", "campus.verify.action"}};
    status.headline = "compact.state.service";
    expect(!cycle(3660023), "ordinary campus verification stays silent");
    status.headline = "compact.state.stopped";
    status.tone = "danger";
    expect(!cycle(3660024), "stale verification action has no active TLS hold");
    s.status = EngineStatus::security;
    s.paused = true;
    s.pause_reason = HoldReason::security;
    s.can_recheck_tls = true;
    expect(!cycle(3660025, true, false, OperationKind::manual), "manual TLS checks stay silent");
    expect(cycle(3660026) && shell.requests == before_tls + 1 &&
           shell.body == win::widen(copy::text("compact.state.security")), "active TLS hold needs verification");
    expect(!cycle(3960026), "no duplicate TLS reminder after throttle");
    s.can_release_tls = true;
    expect(!cycle(4260026) && shell.requests == before_tls + 1, "verified TLS does not prompt another verification");
    s.can_release_tls = false;
    status.headline = "compact.state.online";
    status.protected_online = true;
    status.tone = "success";
    expect(cycle(4260026) && shell.title == L"已停止登录", "online protected TLS recheck remains actionable");
    tray.clear_issue();
    s.can_recheck_tls = false;
    status.actions = {{"complete", "full"}};
    status.detail = "compact.state.security";
    expect(cycle(4560026) && shell.title == L"已停止登录", "online TLS hold can request a complete probe regardless of tone");
    status.detail.clear();
    status.protected_online = false;
    tray.clear_issue();
    s = ready();
    status.revision.epoch = s.epoch;
    s.recovery_unreadable = s.recovery_write_failed = true;
    status.headline = "compact.recovery.unreadable";
    status.actions = {{"guard", "compact.recovery.settings"}};
    expect(cycle(4860026) && shell.body == win::widen(copy::text("compact.state.journal")),
           "an unreadable journal must not be described as a disk write failure");
    s.recovery_unreadable = false;
    status.headline = "compact.state.storage";
    status.actions = {{"complete", "compact.state.complete"}};
    expect(cycle(5160026) && shell.body == win::widen(copy::text("compact.state.writeFailed")),
           "ordinary persistence failures keep the disk guidance");
    tray.clear_issue();
}

void update_notices(Tray& tray) {
    const int initial = shell.requests;
    shell.accept = false;
    expect(!tray.announce_update("", 10) && shell.requests == initial, "no empty update");
    expect(!tray.announce_update("1.3.0", 10) && shell.requests == initial + 1, "failed update notice");
    expect(!tray.announce_update("1.3.0", 60009) && shell.requests == initial + 1, "delay first retry");
    expect(!tray.announce_update("1.3.0", 60010) && shell.requests == initial + 2, "first retry");
    expect(!tray.announce_update("1.3.0", 360009) && shell.requests == initial + 2, "delay final retry");
    expect(!tray.announce_update("1.3.0", 360010) && shell.requests == initial + 3, "final retry");
    shell.accept = true;
    expect(!tray.announce_update("1.3.0", 760010) && shell.requests == initial + 3, "no repeated attempts");
    expect(tray.announce_update("1.4.0", 760011) && shell.requests == initial + 4, "new version resets limit");
    expect(!shell.realtime && !tray.test_notice() && tray.retry_delay(760011) == 60000,
           "queue update and wait for Explorer, without overwriting it with a test notice");
    expect(tray.balloon_event(NIN_BALLOONHIDE) == Tray::Notice::update &&
        !tray.announce_update("1.4.0", 760012) && tray.announce_update("1.4.0", 820011),
        "hidden without a show event permits one delayed retry");
    expect(tray.balloon_event(NIN_BALLOONSHOW) == Tray::Notice::update && !tray.retry_delay() &&
        !tray.announce_update("1.4.0", 1420011), "shown update consumes the retry budget");
    const auto withdrawals = shell.withdrawals;
    tray.clear_issue();
    expect(shell.withdrawals == withdrawals, "showing the panel keeps the update notice");
    tray.withdraw(Tray::Notice::update);
    expect(shell.withdrawals == withdrawals + 1, "update withdrawal after dismiss");
    expect(tray.test_notice() && !shell.realtime && !tray.test_notice() &&
        tray.balloon_event(NIN_BALLOONSHOW) == Tray::Notice::test &&
        tray.balloon_event(NIN_BALLOONUSERCLICK) == Tray::Notice::test && !tray.notice_pending(),
        "test clicks return to settings and never confirm a real release");
    expect(tray.announce_update("1.5.0", 1520011) &&
        tray.balloon_event(NIN_BALLOONUSERCLICK) == Tray::Notice::update && !tray.retry_delay(),
        "an update click alone confirms display");
}

void startup_and_timer_failure() {
    shell = {};
    shell.window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    expect(shell.window != nullptr, "isolated unavailable timer host");
    if (!shell.window) return;
    shell.online = true;
    Tray tray({fake_notify, fake_rect, deny_timer});
    tray.update("idle", false, L"Waiting", true);
    expect(!tray.ready() && !shell.current && !shell.attempts && !shell.modifications, "preload without shell calls");
    tray.add(shell.window, nullptr);
    expect(tray.ready() && shell.attempts == 1 && !shell.modifications && shell.tip == L"Waiting" &&
           tray.has_mark() && tray.mark().kind == design::Mark::idle, "first frame already shows actual state");
    tray.update("online", false, L"Online");
    const auto start = shell.modifications;
    tray.update("busy", false, L"Checking");
    const auto wave = tray.mark();
    expect((limit_motion() || shell.denied_frames == 1) && shell.modifications == start + 1 &&
           shell.tip == L"Checking" && wave.kind == design::Mark::busy && wave.wave == 2.2,
           "failed frame timer publishes a static wave, never the previous online shape");
    const int denied = shell.denied_frames;
    tray.tick();
    expect(shell.denied_frames == denied && shell.modifications == start + 1, "no orphaned frame timer");
    tray.update("online", false, L"Online");
    expect(tray.mark().kind == design::Mark::ok && shell.tip == L"Online", "completion restores a straight line");
    tray.remove();
    shell.accept = false;
    tray.add(shell.window, nullptr);
    shell.accept = true;
    tray.tick();
    expect(!tray.ready() && shell.denied_retries == 1 && shell.attempts == 2, "no phantom registration timer");
    tray.update("disconnected", false, L"Disconnected", true);
    expect(tray.ready() && shell.tip == L"Disconnected" && shell.attempts == 3, "latest state retries registration");
    tray.remove();
    DestroyWindow(shell.window);
    shell = {};
}

void shell_lifecycle() {
    shell.window = CreateWindowExW(0, L"STATIC", L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    expect(shell.window != nullptr, "create isolated host");
    if (!shell.window) return;
    Tray tray({fake_notify, fake_rect});
    tray.add(shell.window, nullptr);
    expect(!tray.ready() && shell.icons == 0, "start before explorer");
    tray.suspend_motion();
    shell.online = true;
    tray.tick();
    expect(!tray.ready(), "suspended callback ignored");
    tray.update("online", false, L"Online", true);
    expect(tray.ready() && shell.icons == 1 && tray.version4(), "retry on wake");
    RECT icon{};
    expect(tray.icon_rect(icon) && icon.left == 10, "visible anchor");
    const int visible_modifications = shell.modifications;
    tray.update("online", false, L"Online", true);
    tray.tick();
    expect(shell.modifications == visible_modifications, "no duplicate static publication");
    tray.notify(L"App", L"Check connection");
    expect(shell.realtime, "login notices expire instead of queuing");
    tray.withdraw(Tray::Notice::update);
    expect(shell.messages == 1 && !shell.withdrawals, "retain unrelated notice");
    tray.withdraw();
    tray.withdraw();
    expect(shell.withdrawals == 1, "withdraw once");
    tray.notify(L"App", L"Update available", Tray::Notice::update);
    tray.withdraw();
    expect(shell.messages == 2 && shell.withdrawals == 1, "preserve update notice on recovery");
    tray.withdraw(Tray::Notice::update);
    expect(shell.withdrawals == 2, "withdraw update on request");
    automatic_notices(tray);
    update_notices(tray);
    tray.update("idle", false, L"Waiting", true);
    expect(shell.tip == L"Waiting", "idle tooltip");
    tray.update("attention", false, L"Review login", true);
    expect(shell.tip == L"Review login", "distinct attention tooltip");
    shell.visible = false;
    tray.update("busy", true, L"Checking", false);
    expect(!tray.icon_rect(icon), "missing anchor");
    const int hidden_modifications = shell.modifications;
    for (int i = 0; i < 8; ++i) tray.tick();
    expect(shell.modifications == hidden_modifications, "hidden animation inactive");
    shell.visible = true;
    shell.icons = 0;
    shell.v4 = false;
    tray.add(shell.window, nullptr);
    expect(tray.ready() && !tray.version4() && shell.icons == 1, "explorer restart with legacy callbacks");
    shell.accept = false;
    tray.update("attention", false, L"Attention", true);
    expect(!tray.ready() && shell.icons == 0, "failed update removes registration");
    shell.accept = true;
    shell.v4 = true;
    tray.tick();
    expect(tray.ready() && tray.version4() && shell.icons == 1, "timer retries registration");
    tray.remove();
    tray.remove();
    tray.tick();
    expect(!tray.ready() && shell.icons == 0 && shell.version_requests == 3, "idempotent removal");
    expect(!IsWindowVisible(shell.window), "host remains hidden");
    DestroyWindow(shell.window);
    shell.window = nullptr;
}
}  // namespace

int main() {
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    menu_dispatch();
    login_ownership();
    completion_source();
    menu_changes();
    pause_and_resume();
    events();
    startup_and_timer_failure();
    shell_lifecycle();
    collapse_glyphs();
    collapse_shell();
    CoUninitialize();
    std::printf("tray selection: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
