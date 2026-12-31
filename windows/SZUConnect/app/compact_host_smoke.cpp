#include "main_window.hpp"
#include "compact_home.hpp"
#include "record_feedback.hpp"
#include "szu/win/system.hpp"
#include "window_frame.hpp"
#include "../tests/compact_hidden_access_checks.hpp"
#include "../tests/compact_navigation_checks.hpp"

#include <commctrl.h>
#include <windowsx.h>
#include <dwmapi.h>
#include <imm.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <semaphore>
#include <set>
#include <string_view>
#include <utility>
#include <wincodec.h>
#include <wrl/client.h>

namespace szu::app {
struct OfflineExportFixture {
    static void publish(AppController& app, const char* key) {
        if (!app.offline_smoke() || app.diagnostics_export_picking() || app.diagnostics_export_running()) return;
        {
            std::lock_guard lock(app.diagnostics_export_mutex_);
            app.diagnostics_export_inbox_ = key;
        }
        app.on_changed();
    }
};

namespace {
bool smoke_option(const wchar_t* name) {
    wchar_t flag[2]{};
    return GetEnvironmentVariableW(name, flag, 2) == 1 && flag[0] == L'1';
}

bool exercise_animation() {
    wchar_t flag[2]{};
    return GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_MOTION", flag, 2) == 1 && flag[0] == L'1';
}

// An isolated backing window makes the *composited* transmission measurable.
// Compare both colours in one frame. No screen image or desktop pixels are saved.
struct DragBackdrop {
    HWND window{};
    LONG middle{};
    ~DragBackdrop() { if (window) DestroyWindow(window); }

    bool show(HWND host, RECT client, int extension) {
        middle = (client.left + client.right) / 2 - extension / 4;
        window = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"STATIC", L"", WS_POPUP | SS_NOTIFY,
            client.left - extension, client.top - extension, client.right - client.left + extension,
            client.bottom - client.top + extension, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!window) return false;
        const BOOL instant = TRUE;
        DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &instant, sizeof instant);
        if (!SetWindowPos(window, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_SHOWWINDOW)) return false;
        UpdateWindow(window);
        RECT left{}, right{};
        GetClientRect(window, &left);
        right = left;
        left.right = right.left = middle - client.left + extension;
        const auto dc = GetDC(window);
        if (!dc) return false;
        const auto brush = static_cast<HBRUSH>(GetStockObject(DC_BRUSH));
        SetDCBrushColor(dc, RGB(96, 112, 16));
        FillRect(dc, &left, brush);
        SetDCBrushColor(dc, RGB(96, 112, 240));
        FillRect(dc, &right, brush);
        ReleaseDC(window, dc);
        GdiFlush();
        return SetWindowPos(host, HWND_TOP, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE) != FALSE;
    }

    int sample(HWND host, RECT client) const {
        if (!window) return -1;
        const auto offset = (client.right - client.left) / 5;
        const POINT a{middle - offset, client.top + (client.bottom - client.top) / 3}, b{middle + offset, a.y};
        for (int i = 0; i < 5; ++i) DwmFlush();
        if (WindowFromPoint(a) != host || WindowFromPoint(b) != host) return -1;
        RECT bounds{};
        GetWindowRect(window, &bounds);
        const LONG y = bounds.top + 8;
        if (WindowFromPoint({a.x, y}) != window || WindowFromPoint({b.x, y}) != window) return -1;
        const auto display = GetDC(nullptr);
        if (!display) return -1;
        const COLORREF low = GetPixel(display, a.x, a.y), high = GetPixel(display, b.x, b.y);
        const int scale = int(GetBValue(GetPixel(display, b.x, y))) - int(GetBValue(GetPixel(display, a.x, y)));
        ReleaseDC(nullptr, display);
        if (scale < 200 || low == CLR_INVALID || high == CLR_INVALID) return -1;
        return int(GetBValue(high)) - int(GetBValue(low));
    }
};

// Include sent-message work in PeekMessage, and separate the idle wait from
// queued handlers. Never record message parameters, HWNDs or input contents.
struct TrayPumpTiming {
    UINT count{}, slowest{};
    double peek{}, idle{}, dispatch{}, longest{};
    double previous{}, advance{}, end{};

    void handoff(double last_frame, double frame_start, double frame_end) {
        previous = last_frame;
        advance = frame_start;
        end = frame_end;
    }
    void report(const TrayPopup::FlightTiming& flight) const {
        std::printf("projection frames=%u glyphReused=%u firstQueue=%u peek=%.2f idle=%.2f dispatch=%.2f slowestMsg=0x%X slowestMs=%.2f\n",
                    flight.frames, flight.reused, count, peek * 1000, idle * 1000, dispatch * 1000, slowest, longest * 1000);
        const auto& h = flight.handoff;
        if (h.painted && end)
            std::printf("handoff wait=%.2f prepare=%.2f shadow=%.2f unmask=%.2f flushCalled=%d dwmFlush=%.2f nativePaint=%.2f tail=%.2f transfer=%.2f\n",
                        (advance - previous) * 1000, (h.start - advance) * 1000, (h.shadow - h.start) * 1000,
                        (h.unmasked - h.shadow) * 1000, int(h.flush), (h.synced - h.unmasked) * 1000,
                        (h.painted - h.synced) * 1000, (end - h.painted) * 1000, (h.painted - h.start) * 1000);
    }
};

bool pump_animation(TrayPumpTiming* timing = nullptr) {
    MSG message{};
    const auto start = timing ? motion_clock() : 0.;
    const auto queued = PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE);
    const auto ready = timing ? motion_clock() : 0.;
    if (timing) timing->peek += ready - start;
    if (queued) {
        if (message.message == WM_QUIT) {
            PostQuitMessage(static_cast<int>(message.wParam));
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
        if (timing && message.message != CompactWindow::frame_message) {
            const auto cost = motion_clock() - ready;
            ++timing->count;
            timing->dispatch += cost;
            if (cost > timing->longest) {
                timing->longest = cost;
                timing->slowest = message.message;
            }
        }
    } else {
        MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (timing) timing->idle += motion_clock() - ready;
    }
    return true;
}

bool readable_feedback(Accessibility& access, const char* id, const std::wstring& expected) {
    Microsoft::WRL::ComPtr<IRawElementProviderFragment> node;
    Microsoft::WRL::ComPtr<IRawElementProviderSimple> provider;
    node.Attach(access.retained_node_for_smoke(id));
    if (!node || FAILED(node.As(&provider))) return false;
    VARIANT name{}, setting{};
    const bool readable = SUCCEEDED(provider->GetPropertyValue(UIA_NamePropertyId, &name)) &&
        name.vt == VT_BSTR && name.bstrVal && expected == name.bstrVal &&
        SUCCEEDED(provider->GetPropertyValue(UIA_LiveSettingPropertyId, &setting)) &&
        setting.vt == VT_I4 && setting.lVal == Polite;
    VariantClear(&name);
    VariantClear(&setting);
    return readable;
}

std::uint8_t* bitmap_pixels(SmokeFrame& frame) {
    static_assert(sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER) == kSmokeBitmapHeaderBytes);
    const UINT stride = frame.width * 4;
    const UINT bytes = stride * frame.height;
    frame.bmp.resize(kSmokeBitmapHeaderBytes + bytes);
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfSize = static_cast<DWORD>(frame.bmp.size());
    file.bfOffBits = kSmokeBitmapHeaderBytes;
    BITMAPINFOHEADER info{};
    info.biSize = sizeof(info);
    info.biWidth = static_cast<LONG>(frame.width);
    info.biHeight = -static_cast<LONG>(frame.height);
    info.biPlanes = 1;
    info.biBitCount = 32;
    info.biCompression = BI_RGB;
    info.biSizeImage = bytes;
    std::memcpy(frame.bmp.data(), &file, sizeof(file));
    std::memcpy(frame.bmp.data() + sizeof(file), &info, sizeof(info));
    return frame.bmp.data() + kSmokeBitmapHeaderBytes;
}

bool encode_frame(IWICBitmap* image, SmokeFrame& frame) {
    auto* pixels = bitmap_pixels(frame);
    const UINT stride = frame.width * 4;
    const UINT bytes = stride * frame.height;
    if (FAILED(image->CopyPixels(nullptr, stride, bytes, pixels))) return false;
    for (unsigned i = 4; i < bytes; i += 4) {
        if (std::memcmp(pixels, pixels + i, 3)) ++frame.ink;
    }
    return frame.ink >= 16 && frame.ink < frame.width * frame.height;
}

bool sample_host_mask(HWND host, SmokeTraySample& sample) {
    RECT bounds{};
    if (!GetWindowRect(host, &bounds) || IsRectEmpty(&bounds)) return false;
    sample.width = static_cast<unsigned>(bounds.right - bounds.left);
    sample.height = static_cast<unsigned>(bounds.bottom - bounds.top);
    sample.visible = IsWindowVisible(host) != FALSE;
    sample.layered = (GetWindowLongPtrW(host, GWL_EXSTYLE) & WS_EX_LAYERED) != 0;
    RECT clip{};
    const int kind = GetWindowRgnBox(host, &clip);
    if (kind != ERROR && kind != NULLREGION) {
        sample.clip_width = static_cast<unsigned>(clip.right - clip.left);
        sample.clip_height = static_cast<unsigned>(clip.bottom - clip.top);
    }
    // Only the moving ink has a layered style. The host keeps its native
    // compositor surface and a changing input region throughout the flight.
    return !sample.layered;
}

struct TrayShowObserver {
    HWND host;
    SmokeTrayTrace& trace;
    bool guarded = false;
    bool painted_seed = false;
    bool drop_seed = false;
    std::function<void()> on_reverse_show{};
    std::function<void()> after_paint{};
    static LRESULT CALLBACK observe(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR ref) {
        auto& self = *reinterpret_cast<TrayShowObserver*>(ref);
        if (message == WM_SIZE) ++self.trace.sizes;
        const bool show = message == WM_SHOWWINDOW && wparam;
        const bool position = message == WM_WINDOWPOSCHANGED && lparam &&
                              (reinterpret_cast<const WINDOWPOS*>(lparam)->flags & SWP_SHOWWINDOW);
        if (self.guarded && (show || position)) {
            if (show) ++self.trace.shows;
            if (position) ++self.trace.positions;
            SmokeTraySample sample;
            if (!sample_host_mask(window, sample) || sample.layered || !sample.clip_width || !sample.clip_height ||
                sample.clip_width * 3 >= sample.width || sample.clip_height * 3 >= sample.height)
                self.trace.masked_before_show = false;
            if (position && self.on_reverse_show) {
                auto refresh = std::move(self.on_reverse_show);
                self.on_reverse_show = {};
                refresh();
            }
        }
        if (self.guarded && message == WM_PAINT && IsWindowVisible(window)) {
            RECT clip{}, client{};
            if (GetWindowRgnBox(window, &clip) == SIMPLEREGION && GetClientRect(window, &client) &&
                clip.right - clip.left == 1 && clip.bottom - clip.top == 1 &&
                PtInRect(&client, {clip.left, clip.top})) {
                if (std::exchange(self.drop_seed, false)) {
                    ValidateRect(window, nullptr);
                    return 0;
                }
                self.painted_seed = true;
            }
        }
        const auto result = DefSubclassProc(window, message, wparam, lparam);
        if (message == WM_PAINT && self.after_paint) self.after_paint();
        return result;
    }
    bool install() {
        return SetWindowSubclass(host, observe, 1, reinterpret_cast<DWORD_PTR>(this)) != FALSE;
    }
    ~TrayShowObserver() { RemoveWindowSubclass(host, observe, 1); }
};

bool sample_submitted_layer(HWND host, const TrayPopup& popup, SmokeFrame& frame, std::size_t& remaining) {
    std::vector<std::uint8_t> pixels;
    if (!popup.read_smoke_frame(host, frame.width, frame.height, pixels) || !frame.width || !frame.height ||
        pixels.size() != 4ULL * frame.width * frame.height || pixels.size() + kSmokeBitmapHeaderBytes > remaining)
        return false;
    auto* output = bitmap_pixels(frame);
    remaining -= frame.bmp.size();
    // Composite the submitted premultiplied pixels over a fixed gray background.
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        const unsigned alpha = pixels[i + 3];
        if (alpha) ++frame.ink;
        for (unsigned channel = 0; channel < 3; ++channel)
            output[i + channel] = static_cast<std::uint8_t>(std::min(255u, pixels[i + channel] + (255u - alpha) / 2));
        output[i + 3] = 255;
    }
    return true;
}
}

bool MainWindow::capture_compact_scenes() {
    using Microsoft::WRL::ComPtr;
    ComPtr<IWICImagingFactory> imaging;
    Canvas shot;
    if (!shot.init() || FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                             IID_PPV_ARGS(&imaging)))) return false;
    for (std::string_view name : kSmokeFrameLabels) {
        SmokeFrame frame;
        frame.page = name;
        frame.dark = name.ends_with("-dark");
        frame.text_scale = name == "login-max" ? 2.f : name.ends_with("-large") ? 1.5f : 1.f;
        frame.dpi = name == "home-125" ? 120 : name == "home-150" ? 144 : name == "home-175" ? 168 :
                    name == "home-200" ? 192 : 96;
        UiState ui;
        ui.home_form_offered = ui.home_reduced_motion = true;
        ui.anchored = name.starts_with("home");
        ViewContext ctx{*app_, ui, hwnd_, [] {}, [](const std::string&) {}, [] {}, [](const std::string&) {}};
        Scene scene;
        float width = CompactWindow::width, height = name == "home-large" ? 240.f : 160.f;
        std::string target = "home.signal";
        const bool split = name.starts_with("split-");
        if (name.starts_with("details") || name == "network-short") {
            ui.advanced_network = true;
            ui.detail_station = 2;
            if (name == "network-short") { width = CompactWindow::split_width; height = 180; }
            else height = 480;
            target = "network.station.internet";
        } else if (name.starts_with("history") || split) {
            ui.page = Page::records;
            ui.history_searching = name == "history-search";
            if (split) width = static_cast<float>(name == "split-560" ? CompactWindow::split_width : CompactWindow::expanded_width);
            height = split ? 390.f : 480.f;
            target = ui.history_searching ? "records.search" : "records.filter";
        } else if (name.starts_with("login") || name == "detection" || name == "general") {
            ui.page = Page::settings;
            ui.tool = "settings";
            ui.settings_tab = name == "detection" ? 1 : name == "general" ? 2 : 0;
            width = CompactWindow::utility_width;
            height = frame.text_scale == 1 ? 430.f : 660.f;
            target = "settings.tab." + std::to_string(ui.settings_tab);
        } else if (name.starts_with("help")) {
            ui.tool = "help";
            if (name == "help-search") ui.help_search = L"Wi-Fi";
            width = CompactWindow::utility_width; height = CompactWindow::utility_height;
            target = "help.search";
        } else if (name == "about" || name == "licenses") {
            ui.tool = "about";
            ui.licenses_expanded = name == "licenses";
            width = 320; height = ui.licenses_expanded ? 550.f : 360.f;
            target = "about.licenses.disclosure";
        } else if (name == "proxy") {
            ui.tool = "proxyAssistant";
            ui.proxy_client_picker = false;
            ui.proxy_assistant_client = 0;
            width = CompactWindow::utility_width; height = 530;
            target = "proxy.changeClient";
        }
        shot.set_dpi(static_cast<float>(frame.dpi));
        shot.set_text_scale(frame.text_scale);
        const bool fit = ui.anchored || (!ui.tool.empty() && frame.text_scale == 1);
        if (fit) {
            build_scene(scene, shot, ctx, width, height);
            if (scene.layers.empty()) return false;
            height = static_cast<float>(std::max(CompactWindow::min_height,
                compact_content_height(scene, ui, !ui.tool.empty())));
        }
        frame.width = static_cast<UINT>(std::ceil(width * frame.dpi / 96.f));
        frame.height = static_cast<UINT>(std::ceil(height * frame.dpi / 96.f));
        ComPtr<IWICBitmap> image;
        if (FAILED(imaging->CreateBitmap(frame.width, frame.height, GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnLoad, &image)) ||
            !shot.attach_bitmap(hwnd_, static_cast<float>(frame.dpi), image.Get())) return false;
        build_scene(scene, shot, ctx, width, height);
        if (scene.layers.empty() || scene.right_pane.has_value() != split ||
            (target.empty() ? scene.top_layer() == 0 : scene.find(target) == nullptr)) return false;
        if (fit) {
            fit_compact_station_group(scene, height, false);
            const auto& page = scene.layers.front();
            if (ui.tool == "settings" && ui.settings_tab == 2) {
                if (height != std::ceil(page.viewport.top + page.content_height) || !scene.find("settings.uninstall")) return false;
                auto& pane = scene.layers.front();
                pane.scroll = pane.content_height;
                scene.clamp_scroll(0);
                const auto row = scene.visible_rect(*scene.find("settings.uninstall"));
                pane.scroll = 0;
                if (row.bottom > pane.viewport.bottom + 1 || row.top < pane.viewport.top) return false;
            } else if (ui.tool != "help" && page.content_height > page.viewport.bottom - page.viewport.top + 1.f) return false;
        }
        if (shot.update_motion(scene, true, true) || !shot.begin()) return false;
        scene.paint_fields = true;
        paint(shot, make_palette(frame.dark, false), scene, {}, width, height, 0);
        if (!shot.end() || !encode_frame(image.Get(), frame)) return false;
        smoke_result_.visual_frames.push_back(std::move(frame));
        ++smoke_result_.checked_layouts;
    }
    return true;
}

bool MainWindow::check_compact_host() {
    auto& result = smoke_result_;
    const auto expect = [&result](bool ok, const char* failure, bool native = false) {
        if (!ok) { result.failure = failure; return false; }
        ++result.interaction_checks;
        if (native) ++result.native_edits;
        return true;
    };
    const auto edit = [](MainWindow& w, const std::string& id) -> HWND {
        const auto it = w.edits_.find(id);
        return it != w.edits_.end() && IsWindowVisible(it->second) && IsWindowEnabled(it->second) ? it->second : nullptr;
    };
    const auto invoke = [](MainWindow& w, const std::string& id) {
        const auto* item = w.scene_.find(id);
        if (!w.host_interactive() || !item || !item->action || !item->enabled || item->layer != w.scene_.top_layer()) return false;
        auto action = item->action;
        action();
        return true;
    };
    {
        constexpr double now = 1700000000;
        EngineSnapshot down;
        down.mode = MonitoringMode::recover;
        down.epoch = 3;
        down.generation = 2;
        down.busy = true;
        down.busy_kind = OperationKind::automatic;
        down.last_report = ConnectivityReport::simple(false, false);
        down.checked_at = now - 10;
        EngineSnapshot up = down;
        up.busy = false;
        up.busy_kind.reset();
        up.completed_automatic_id = 4;
        up.automatic_recovery_verified = true;
        up.current_attempt_at = now - 4;
        up.last_attempt = LoginAttempt{};
        up.last_attempt->outcome = Outcome::success;
        up.last_report = ConnectivityReport::simple(true, true);
        up.last_report->mode = ProbeMode::complete;
        up.status = EngineStatus::online;
        up.online = true;
        up.checked_at = now;
        CompactStatus online;
        online.headline = "compact.state.online";
        online.network = online.subtitle = L"test";
        const auto observe = [&](EngineSnapshot start, EngineSnapshot finish) {
            RecoveryObservation watch;
            watch.observe(start, now - 10);
            watch.observe(finish, now);
            return watch;
        };
        RecoveryObservation visible;
        visible.observe(down, now - 10, false);
        visible.observe(up, now, false);
        visible.observe(up, now);
        auto unrelated = up;
        unrelated.automatic_recovery_verified = false;
        if (!expect(!visible.restored && !observe(down, unrelated).restored, "noVisibleOrUnrelatedReceipt")) return false;
        auto confirmed = observe(down, up);
        auto partial = online;
        partial.subtitle = L"site unavailable";
        if (!expect(!confirmed.take(up, partial, now), "recoveryDoesNotReplaceIssue") ||
            !expect(confirmed.take(up, online, now) == down.checked_at, "recoveryUsesObservedDisconnect") ||
            !expect(!confirmed.take(up, online, now), "recoveryConsumedOnce")) return false;
        auto limited = up;
        limited.last_report->microsoft.state = EndpointState::timeout;
        limited.last_report->complete_result = CompleteCheckResult::partial;
        auto portal = limited;
        portal.last_report->microsoft.state = EndpointState::redirect;
        portal.last_report->microsoft.authentication_required = true;
        auto quick = up;
        quick.last_report->mode = ProbeMode::quick;
        quick.last_report->microsoft.state = EndpointState::notCompleted;
        auto cancelled = up;
        cancelled.status = EngineStatus::cancelled;
        auto interrupted = up;
        interrupted.last_report->complete_result = CompleteCheckResult::cancelled;
        auto accepted = down;
        accepted.busy = false;
        accepted.busy_kind.reset();
        accepted.status = EngineStatus::accepted;
        accepted.completed_automatic_id = up.completed_automatic_id;
        accepted.last_attempt = up.last_attempt;
        accepted.current_attempt_at = up.current_attempt_at;
        accepted.checked_at = now;
        auto later = up;
        ++later.completed_automatic_id;
        auto other = up;
        ++*other.generation;
        auto system = online;
        system.system_only = true;
        auto deferred = up;
        deferred.last_report->websites_deferred = true;
        auto progress = limited;
        progress.busy = true;
        progress.busy_kind = OperationKind::automatic;
        progress.completed_automatic_id = 0;
        auto pending = observe(down, progress);
        if (!expect(!pending.restored, "inFlightProbeCannotAnnounceRecovery")) return false;
        auto failed = pending;
        failed.observe(accepted, now);
        pending.observe(up, now);
        if (!expect(!failed.restored && pending.take(up, online, now) == down.checked_at, "onlyFinalVerificationCounts") ||
            !expect(observe(down, deferred).take(deferred, online, now).has_value(), "optionalSitesCanWait") ||
            !expect(!observe(down, up).take(up, system, now), "systemProbeCannotConfirmCampusRecovery")) return false;
        for (const auto& invalid : {limited, portal, quick, cancelled, interrupted, accepted, other}) {
            auto watch = observe(down, up);
            if (!expect(!observe(down, invalid).restored && !watch.take(invalid, online, now) &&
                        !watch.take(up, online, now), "invalidRecoveryCannotResurface")) return false;
        }
        if (!expect(!observe(down, up).take(later, online, now), "noReceiptFromAnotherRound")) return false;
        auto manual = down;
        manual.busy_kind = OperationKind::manual;
        auto early = up;
        early.checked_at = now - 5;
        auto stale = down;
        stale.current_attempt_at = up.current_attempt_at;
        auto changed = up;
        ++changed.epoch;
        auto unsubmitted = up;
        unsubmitted.last_attempt->credential_submission_started = false;
        if (!expect(!observe(manual, up).restored, "manualLoginNotRecovery") ||
            !expect(!observe(stale, up).restored, "priorLoginNotRecovery") ||
            !expect(!observe(down, early).restored, "recoveryRequiresSubsequentProbe") ||
            !expect(!observe(down, unsubmitted).restored, "recoveryRequiresSubmission") ||
            !expect(!observe(down, changed).restored, "recoveryCannotCrossNetwork") ||
            !expect(!observe(down, up).take(up, online, now + 301), "recoveryExpires")) return false;
    }
    const auto client_caption = [](MainWindow& window, const char* id) {
        const auto style = static_cast<DWORD>(GetWindowLongPtrW(window.hwnd_, GWL_STYLE));
        const auto* control = window.scene_.find(id);
        if ((style & WS_CAPTION) || !(style & WS_POPUP) || !(style & WS_SYSMENU) ||
            !GetWindowTextLengthW(window.hwnd_) || !window.access_ || !control) return false;
        if (window.owner_) {
            if ((style & WS_MAXIMIZEBOX) || IsZoomed(window.hwnd_)) return false;
            RECT initial_bounds{};
            if (!GetWindowRect(window.hwnd_, &initial_bounds)) return false;
            const auto unchanged = [&] {
                RECT bounds{};
                return !IsZoomed(window.hwnd_) && GetWindowRect(window.hwnd_, &bounds) &&
                       EqualRect(&initial_bounds, &bounds);
            };
            SendMessageW(window.hwnd_, WM_NCLBUTTONDBLCLK, HTCAPTION, 0);
            if (!unchanged()) return false;
            SendMessageW(window.hwnd_, WM_SYSCOMMAND, SC_MAXIMIZE | 2, 0);
            if (!unchanged()) return false;
            RECT rect{};
            GetClientRect(window.hwnd_, &rect);
            POINT edge{rect.right - 1, rect.bottom - 1};
            if (!ClientToScreen(window.hwnd_, &edge) ||
                SendMessageW(window.hwnd_, WM_NCHITTEST, 0, MAKELPARAM(edge.x, edge.y)) != HTBOTTOMRIGHT) return false;
        }
        const auto& r = control->rect;
        POINT center{std::lround((r.left + r.right) * 0.5f * window.host_scale()),
                     std::lround((r.top + r.bottom) * 0.5f * window.host_scale())};
        if (!ClientToScreen(window.hwnd_, &center) ||
            SendMessageW(window.hwnd_, WM_NCHITTEST, 0, MAKELPARAM(center.x, center.y)) != HTCLIENT) return false;
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> fragment;
        Microsoft::WRL::ComPtr<IRawElementProviderSimple> button;
        Microsoft::WRL::ComPtr<IUnknown> invoke_pattern;
        fragment.Attach(window.access_->retained_node_for_smoke(id));
        if (!fragment || FAILED(fragment.As(&button)) ||
            FAILED(button->GetPatternProvider(UIA_InvokePatternId, invoke_pattern.GetAddressOf())) || !invoke_pattern) return false;
        VARIANT name{};
        const bool named = SUCCEEDED(button->GetPropertyValue(UIA_NamePropertyId, &name)) &&
            name.vt == VT_BSTR && name.bstrVal && *name.bstrVal;
        VariantClear(&name);
        return named;
    };
    std::set<std::string> checked_tools;
    static_assert(window_corners(false) == DWMWCP_ROUND && window_corners(true) == DWMWCP_DONOTROUND);
    const auto tool = [this, &checked_tools, &client_caption](const std::string& name, const std::string& destination) -> MainWindow* {
        open_tool(name, destination);
        auto it = tools_.find(name);
        if (it == tools_.end() || !it->second || !it->second->host_interactive()) return nullptr;
        auto* window = it->second.get();
        if (window->app_ != app_ || !window->offline_smoke_ || !window->paint_frame(false)) return nullptr;
        if (checked_tools.insert(name).second) {
            if (!client_caption(*window, name == "settings" ? "settings.close" : name == "help" ? "help.close" :
                                         name == "about" ? "about.close" : "proxy.close")) return nullptr;
            ++smoke_result_.tools_checked;
            ++smoke_result_.interaction_checks;
            DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_DEFAULT;
            const auto read = [&] {
                return SUCCEEDED(DwmGetWindowAttribute(window->hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners));
            };
            if (read()) {
                if (corners != DWMWCP_ROUND) return nullptr;
                auto contrast = window->palette_;
                contrast.high_contrast = true;
                apply_window_frame(window->hwnd_, contrast);
                const bool square = read() && corners == DWMWCP_DONOTROUND;
                apply_window_frame(window->hwnd_, window->palette_);
                if (!square || !read() || corners != DWMWCP_ROUND) return nullptr;
                ++smoke_result_.interaction_checks;
            } else {
                std::printf("DWM corner preference readback unavailable for %s\n", name.c_str());
            }
        }
        return window;
    };
    hide_to_tray();
    show_and_focus();
    if (!expect(ui_.compact && !ui_.anchored && host_interactive(), "detachedHost") ||
        !expect(client_caption(*this, "compact.close") && client_caption(*this, "compact.maximize") &&
                client_caption(*this, "compact.minimize"), "singleClientCaption") ||
        !expect(scene_.find("home.signal") && paint_frame(false), "signalMissing")) return false;
    if (!expect(offline_smoke_ && app_->offline_smoke() && !owner_, "isolatedTrayLogin")) return false;
    HWND sink = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance_, nullptr);
    if (!expect(sink != nullptr, "trayLoginSink")) return false;
    if (!check_compact_navigation(hwnd_, sink, app_, ctx_, ui_, [this] { rebuild(); }, expect)) {
        DestroyWindow(sink);
        return false;
    }
    auto original_app = std::move(app_);
    auto original_ctx = std::move(ctx_);
    auto original_ui = std::exchange(ui_, UiState{});
    app_ = std::make_shared<AppController>(sink, RuntimeMode::offlineSmoke, make_offline_portal_runtime());
    ctx_.reset(new ViewContext{*app_, ui_, hwnd_, original_ctx->refresh, original_ctx->open,
                               original_ctx->close, original_ctx->copied});
    const bool tray_review = [&] {
        if (!expect(app_->offline_smoke() && &ctx_->app == app_.get(), "isolatedTrayRuntime")) return false;
        app_->start();
        if (!expect(app_->trust() && app_->check(), "trayPortalCheck")) return false;
        const auto deadline = GetTickCount64() + 2500;
        while ((app_->worker_active() || app_->system_connectivity_running()) && GetTickCount64() < deadline) Sleep(1);
        app_->on_changed();
        rebuild();
        const auto before = app_->snapshot();
        if (!expect(before.trusted && before.has_saved && !before.unsaved_changes &&
                    Tray::login(before) == Tray::Login::connect && ui_.home_presentation &&
                    ui_.home_presentation->offers("login") && compact_can_login_once(before, *ui_.home_presentation),
                    "trayDirectLoginReady")) return false;
        const auto& evidence = app_->runtime_evidence();
        const int probes = evidence.fake_probe_calls;
        const auto generation = app_->context_revision();
        ui_.auto_login_prompt = true;
        ui_.begin_home_area(before);
        ui_.home_form_area = CampusArea::dormitory;
        rebuild();
        const auto reviewing = [&](std::uint64_t form, bool paused) {
            const auto now = app_->snapshot();
            const auto password = edit(*this, "account.password");
            return host_interactive() && IsWindowVisible(hwnd_) && !IsIconic(hwnd_) &&
                ui_.auto_login_prompt && ui_.home_form_generation == form && !ui_.show_password &&
                ui_.home_area_pending(now) && ui_.home_form_area == CampusArea::dormitory &&
                scene_.find("guard.area") && password && SendMessageW(password, EM_GETPASSWORDCHAR, 0, 0) &&
                now.paused == paused && now.area == before.area && now.generation == before.generation &&
                !now.unsaved_changes && !now.busy && evidence.fake_auth_submissions == 0 &&
                evidence.fake_probe_calls == probes;
        };
        for (const int display : {SW_HIDE, SW_SHOWMINNOACTIVE, SW_SHOW}) {
            if (!expect(on_key(VK_ESCAPE) && !ui_.auto_login_prompt && ui_.home_area_pending(app_->snapshot()),
                        "deferTrayAreaOnly")) return false;
            if (display == SW_HIDE && !expect(on_key(VK_ESCAPE), "escapeTrayAreaPanel")) return false;
            if (display == SW_SHOWMINNOACTIVE) ShowWindow(hwnd_, SW_SHOWMINNOACTIVE);
            if (!expect(display == SW_HIDE ? !IsWindowVisible(hwnd_) :
                        display == SW_SHOWMINNOACTIVE ? IsIconic(hwnd_) != FALSE : host_interactive(),
                        "trayWindowState")) return false;
            const auto form = ui_.home_form_generation + 1;
            menu_login(AppController::LoginOrigin::tray);
            if (!expect(reviewing(form, false) && generation == app_->context_revision(),
                        display == SW_HIDE ? "trayAreaRestoresHidden" :
                        display == SW_SHOWMINNOACTIVE ? "trayAreaRestoresMinimized" : "trayAreaVisible", true)) return false;
            menu_login(AppController::LoginOrigin::tray);
            if (!expect(reviewing(form, false) && generation == app_->context_revision(), "trayAreaOnlyOnce")) return false;
        }
        if (!expect(on_key(VK_ESCAPE) && app_->set_mode(MonitoringMode::recover), "trayAreaEnableResume")) return false;
        app_->pause();
        rebuild();
        if (!expect(ui_.home_presentation && ui_.home_presentation->offers("resume") &&
                    app_->snapshot().paused && !ui_.auto_login_prompt, "trayAreaResumeReady")) return false;
        const auto form = ui_.home_form_generation + 1;
        compact_resume(*ctx_);
        if (!expect(reviewing(form, true), "resumeReviewBeforeConfirm")) return false;
        compact_resume(*ctx_);
        return expect(reviewing(form, true), "resumeReviewOnlyOnce");
    }();
    hide_to_tray();
    app_->shutdown();
    const auto& fixture = app_->runtime_evidence();
    const bool isolated = !fixture.formal_services_created && !fixture.production_storage_accesses && !fixture.vault_accesses &&
        !fixture.network_calls && !fixture.wifi_calls && !fixture.watchers_started && !fixture.autostart_writes &&
        !fixture.fake_auth_submissions && fixture.fake_probe_calls > 0;
    scene_.widgets.clear();
    ctx_ = std::move(original_ctx);
    app_ = std::move(original_app);
    ui_ = std::move(original_ui);
    DestroyWindow(sink);
    if (!tray_review || !expect(isolated, "trayReviewIsolatedAfterShutdown")) return false;
    show_and_focus();
    Microsoft::WRL::ComPtr<IRawElementProviderFragment> pending;
    Microsoft::WRL::ComPtr<IInvokeProvider> pending_action;
    pending.Attach(access_->retained_node_for_smoke("compact.more"));
    if (!expect(pending && SUCCEEDED(pending.As(&pending_action)) && pending_action &&
                SUCCEEDED(pending_action->Invoke()) && !pending_activations_.empty(), "queueBeforeDialog")) return false;
    EnableWindow(hwnd_, FALSE);
    if (!expect(hidden_access_locked(pending.Get(), *access_, "compact.more"), "disabledRootCannotEnumerate") ||
        !expect(!host_interactive() && pending_activations_.empty() && FAILED(pending_action->Invoke()), "modalRejectsInvoke")) return false;
    EnableWindow(hwnd_, TRUE);
    if (!expect(restored_access_renewed(pending.Get()), "renewedAccessibleChildren") ||
        !expect(host_interactive() && pending_activations_.empty() && FAILED(pending_action->Invoke()), "dialogInvalidatesOldAction")) return false;
    navigate_compact("network");
    if (!expect(ui_.advanced_network && scene_.find("network.station.access"), "openNetwork")) return false;
    const int selected_station = ui_.detail_station;
    if (!expect(selected_station >= 0 && selected_station < 3, "panelInitialStation")) return false;
    hide_to_tray();
    ui_.detail_station = -1;
    navigate_compact("network", true);
    if (!expect(host_interactive() && ui_.anchored && ui_.advanced_network && ui_.page == Page::connection &&
                ui_.detail_station == selected_station && scene_.find("network.station.access"),
                "trayInitialStationMatchesPanel")) return false;
    if (exercise_animation()) {
        exercise_controls_ = true;
        update_signal_timer();
        const auto select_station = [&](int index, bool reverse) {
            const bool covered_before = canvas_.occluded();
            const bool stopped_before = occlusion_stopped_signal_;
            const char* id = index == 0 ? "network.station.access" :
                index == 1 ? "network.station.campus" : "network.station.internet";
            const int target = index == ui_.detail_station ? -1 : index;
            const double start = motion_clock();
            if (!invoke(*this, id) || ui_.detail_station != target || !ui_.anchored) return false;
            const bool animate = control_motion_allowed();
            const bool dot_active = signal_timer_armed_;
            int samples = 0;
            double previous = -1;
            do {
                if (motion_clock() - start > 2 || !host_interactive() || !pump_animation()) return false;
                for (const auto& item : scene_.widgets) {
                    if (item.tone != "stationChevron" || item.anchor.back() - '0' != index) continue;
                    if (item.look.on > 0 && item.look.on < 1 && item.look.on != previous) {
                        ++samples;
                        previous = item.look.on;
                    }
                    break;
                }
                if (animate && reverse && samples && motion_clock() - start >= .075) break;
            } while (station_motion_.moving() || compact_window_.resizing());
            std::printf("detail station=%d samples=%d reverse=%d animated=%d signal=%d elapsed=%.1f ms covered=%d->%d stopped=%d->%d\n",
                        target, samples, int(reverse), int(animate), int(dot_active), (motion_clock() - start) * 1000,
                        int(covered_before), int(canvas_.occluded()), int(stopped_before), int(occlusion_stopped_signal_));
            if (!animate) return !station_motion_.moving();
            if (scene_.signal_input && scene_.signal_input->visible && !dot_active) return false;
            return reverse ? samples > 0 && station_motion_.moving() :
                samples >= 2 && !station_motion_.moving() && closing_facts_.empty();
        };
        if (ui_.detail_station != 0 && !expect(select_station(0, false), "detailWifi")) return false;
        if (!expect(select_station(1, false), "detailCampus") ||
            !expect(select_station(2, true), "detailInternetPartial") ||
            !expect(select_station(1, false), "detailReverse") ||
            !expect(select_station(2, false), "detailInternet") ||
            !expect(select_station(2, false), "detailCollapse")) return false;
        exercise_controls_ = false;
    }
    hide_to_tray();
    navigate_compact("records", true);
    if (!expect(host_interactive() && ui_.anchored && !ui_.advanced_network && ui_.page == Page::records &&
                scene_.find("records.filter"), "trayShowsHistoryWithoutDetails")) return false;
    hide_to_tray();
    show_and_focus();
    navigate_compact("network");
    if (!expect(!ui_.anchored && ui_.advanced_network && ui_.detail_station == selected_station,
                "standaloneInitialStation")) return false;
    const auto network_copies = smoke_copy_announcements_;
    ctx_->copied("network.more");
    rebuild();
    if (!expect(smoke_copy_announcements_ == network_copies + 1 &&
                readable_feedback(*access_, "network.copy.feedback", T("records.copyDone")), "networkCopyLive")) return false;
    rebuild();
    if (!expect(smoke_copy_announcements_ == network_copies + 1, "networkCopySilentRebuild")) return false;
    ctx_->copied("network.more");
    rebuild();
    if (!expect(smoke_copy_announcements_ == network_copies + 2 &&
                readable_feedback(*access_, "network.copy.feedback", T("records.copyDone")), "networkCopyRepeat")) return false;
    KillTimer(hwnd_, kTimerFeedback);
    ui_.copied.clear();
    rebuild();
    if (width_dip() < CompactWindow::split_width) {
        SendMessageW(hwnd_, WM_NCLBUTTONDBLCLK, HTCAPTION, 0);
        if (!expect(ui_.advanced_network && ui_.page == Page::connection, "expandRetainsNetwork")) return false;
        if (scene_.right_pane) {
            auto& left = scene_.layers.front();
            auto& right = *scene_.right_pane;
            left.scroll = right.scroll = 0;
            left.content_height = right.content_height = height_dip() + 150;
            const auto wheel = [&](float x) {
                POINT point{static_cast<LONG>(x * host_scale()), static_cast<LONG>(height_dip() * host_scale() / 2)};
                ClientToScreen(hwnd_, &point);
                SendMessageW(hwnd_, WM_MOUSEWHEEL, MAKEWPARAM(0, -WHEEL_DELTA), MAKELPARAM(point.x, point.y));
            };
            wheel(left.viewport.left + 16);
            if (!expect(left.scroll > 0 && right.scroll == 0, "leftScrollIndependent")) return false;
            const float offset = left.scroll;
            wheel(right.viewport.left + 16);
            if (!expect(right.scroll > 0 && left.scroll == offset, "rightScrollIndependent")) return false;
        }
        compact_window_.toggle_width(hwnd_, false);
        rebuild();
    }
    if (!expect(ui_.advanced_network && scene_.find("network.station.access"), "narrowRetainsNetwork") ||
        !expect(on_key(VK_ESCAPE) && !ui_.advanced_network && IsWindowVisible(hwnd_), "closeNetwork")) return false;
    if (!ui_.anchored && !IsZoomed(hwnd_) && width_dip() < CompactWindow::split_width) {
        if (!expect(invoke(*this, "compact.maximize") && ui_.page == Page::records && !IsZoomed(hwnd_),
                    "captionOpensWideHistory")) return false;
        if (width_dip() >= CompactWindow::split_width) {
            if (!expect(ui_.maximized && invoke(*this, "compact.maximize") && ui_.page == Page::connection &&
                        !ui_.maximized && !ui_.advanced_network, "captionRestoresPanel")) return false;
        } else {
            compact_window_.toggle_width(hwnd_, false);
            navigate_compact("home");
        }
    }
    navigate_compact("showRecords");
    if (!expect(ui_.page == Page::records && scene_.find("records.filter") && paint_frame(false), "openHistory")) return false;
    const auto record_copies = smoke_copy_announcements_;
    copy_record_summary(*ctx_);
    rebuild();
    if (!expect(smoke_copy_announcements_ == record_copies + 1 &&
                readable_feedback(*access_, "records.feedback", T("records.copyFailed")), "recordCopyFailureLive")) return false;
    rebuild();
    if (!expect(smoke_copy_announcements_ == record_copies + 1, "recordCopySilentRebuild")) return false;
    copy_record_summary(*ctx_);
    rebuild();
    if (!expect(smoke_copy_announcements_ == record_copies + 2 &&
                readable_feedback(*access_, "records.feedback", T("records.copyFailed")), "recordCopyFailureRepeat")) return false;
    pending.Reset();
    pending.Attach(access_->retained_node_for_smoke("records.feedback"));
    copy_record_summary(*ctx_);
    OfflineExportFixture::publish(*app_, "records.exportDone");
    rebuild();
    if (!expect(pending && pending->SetFocus() == static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE) &&
                smoke_copy_announcements_ == record_copies + 2 && smoke_export_announcements_ == 1 &&
                readable_feedback(*access_, "records.feedback", T("records.exportDone")),
                "recordExportLive")) return false;
    rebuild();
    if (!expect(smoke_export_announcements_ == 1, "recordExportNotRepeated")) return false;
    ui_.records_feedback.clear();
    OfflineExportFixture::publish(*app_, "");
    rebuild();
    if (!expect(!scene_.find("records.feedback"), "recordFeedbackCleared")) return false;
    {
        const auto filter = ui_.history_filter;
        ui_.history_filter = HistoryFilter::samples;
        rebuild();
        if (!expect(!ui_.history_page.rows.empty(), "historySampleAvailable")) return false;
        const auto selected = ui_.history_page.rows.front();
        const auto id = "records.row." + std::to_string(selected);
        if (!expect(invoke(*this, id) && ui_.history_selection == selected, "openSampleRow")) return false;
        navigate_compact("network.0");
        if (!expect(ui_.advanced_network && ui_.page == Page::connection, "visitAccessStation")) return false;
        navigate_compact("showRecords");
        if (!expect(ui_.history_selection == selected && scene_.find(id) && scene_.find(id)->checked,
                    "historyDetailRoundTrip")) return false;
        navigate_compact("home");
        if (!expect(!ui_.history_selection, "historyExitClearsSelection")) return false;
        ui_.history_filter = filter;
        navigate_compact("showRecords");
    }
    navigate_compact("search");
    auto search = edit(*this, "records.search");
    if (!expect(search && ui_.history_searching, "openHistorySearch", true) ||
        !expect(SetWindowTextW(search, L"offline") && ui_.search == L"offline", "historySearchEdit", true)) return false;
    SetFocus(search);
    const auto has_context = [](HWND window) {
        const auto context = ImmGetContext(window);
        if (context) ImmReleaseContext(window, context);
        return context != nullptr;
    };
    if (!expect(!has_context(hwnd_), "trayHostDoesNotStartComposition", true) ||
        !expect(!GetSystemMetrics(SM_IMMENABLED) || has_context(search), "historySearchKeepsInputContext", true) ||
        !expect(SetWindowTextW(search, L"图书馆") && ui_.search == L"图书馆", "historySearchUnicode", true) ||
        !expect(SetWindowTextW(search, L"offline") && ui_.search == L"offline", "historySearchReset", true)) return false;
    const float original_scale = canvas_.text_rendering_info().text_scale;
    RECT original_rect{};
    GetWindowRect(hwnd_, &original_rect);
    SendMessageW(hwnd_, WM_ENTERSIZEMOVE, 0, 0);
    for (const auto& [height, scale] : {std::pair{420, 1.f}, std::pair{244, 2.25f}, std::pair{420, 2.25f}, std::pair{244, 1.f}}) {
        canvas_.set_text_scale(scale);
        const auto size = CompactWindow::outer_size(hwnd_, static_cast<UINT>(dpi_), CompactWindow::width, height);
        SetWindowPos(hwnd_, nullptr, 0, 0, size.cx, size.cy, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
        rebuild();
        const auto* field = scene_.find("records.search");
        wchar_t retained_search[16]{};
        GetWindowTextW(search, retained_search, 16);
        const auto& viewport = scene_.layers.front().viewport;
        const bool anchored = field && !field->scrolls;
        const float bar_top = anchored ? viewport.top - scene_.compact_history_bar.height : viewport.top;
        const float bar_bottom = anchored ? viewport.top : viewport.bottom;
        if (!expect(field && GetFocus() == search && edit(*this, "records.search") == search &&
            std::wstring_view(retained_search) == L"offline" && scene_.visible_rect(*field).top >= bar_top &&
            scene_.visible_rect(*field).bottom <= bar_bottom, "resizeKeepsNativeSearch", true)) return false;
    }
    canvas_.set_text_scale(original_scale);
    SetWindowPos(hwnd_, nullptr, original_rect.left, original_rect.top, original_rect.right - original_rect.left,
        original_rect.bottom - original_rect.top, SWP_NOACTIVATE | SWP_NOZORDER);
    SendMessageW(hwnd_, WM_EXITSIZEMOVE, 0, 0);
    if (!expect(on_key(VK_ESCAPE) && !ui_.history_searching && ui_.search.empty(), "closeHistorySearch") ||
        !expect(!IsWindowVisible(search) && GetWindowTextLengthW(search) == 0 && !SendMessageW(search, EM_CANUNDO, 0, 0),
                "hideHistorySearch", true) ||
        !expect(ui_.page == Page::records && on_key(VK_ESCAPE) && ui_.page == Page::connection, "closeHistory")) return false;
    for (const auto* destination : {"network", "records"}) {
        navigate_compact("search");
        if (!expect(SetWindowTextW(search, L"offline-switch") && ui_.history_searching && !ui_.search.empty(),
                    "historyBeforeSwitch")) return false;
        ui_.history_selection = 42;
        ui_.history_offset = 8;
        ui_.history_limit = 16;
        scene_.layers.front().scroll = 40;
        navigate_compact(destination);
        if (!expect(!ui_.history_searching && ui_.search.empty() && !ui_.history_selection &&
                    !ui_.history_offset && ui_.history_limit == 8 && ui_.history_scroll == 0 &&
                    !IsWindowVisible(search) && !GetWindowTextLengthW(search) && !SendMessageW(search, EM_CANUNDO, 0, 0),
                    "switchClearsHistoryState")) return false;
        navigate_compact("home");
    }
    auto* settings = tool("settings", "account");
    if (!expect(settings && settings->ui_.page == Page::settings, "openSettings")) return false;
    const auto fits = [settings] {
        const auto& page = settings->scene_.layers.front();
        return page.content_height <= page.viewport.bottom - page.viewport.top + 1.f;
    };
    for (const auto* id : {"account.account", "account.password", "account.save"}) {
        auto& scene = settings->scene_;
        const auto* item = scene.find(id);
        if (!expect(item && scene.visible_rect(*item).top >= scene.viewport(*item).top &&
                    scene.visible_rect(*item).bottom <= scene.viewport(*item).bottom, "loginEditorVisible")) return false;
    }
    auto field = edit(*settings, "account.account");
    const auto saved_account = app_->draft().account;
    auto secret = edit(*settings, "account.password");
    Microsoft::WRL::ComPtr<IRawElementProviderFragment> reveal;
    Microsoft::WRL::ComPtr<IInvokeProvider> old_reveal;
    reveal.Attach(settings->access_->retained_node_for_smoke("account.show"));
    if (!expect(field && secret && field != secret, "loginEdits", true) ||
        !expect(reveal && SUCCEEDED(reveal.As(&old_reveal)) && old_reveal &&
            SUCCEEDED(old_reveal->Invoke()) && !settings->pending_activations_.empty(), "queueDraftAction") ||
        !expect(SetWindowTextW(field, L"offline-revision") && settings->pending_activations_.empty() &&
            FAILED(old_reveal->Invoke()) && !settings->ui_.show_password, "retiredDraftAction", true)) return false;
    app_->discard_draft();
    settings->rebuild();
    {
        // 弹出对话框时系统输入框会藏起来，底下的字由画面代画。密码只能画圆点，关掉后画面里不能留下任何内容。
        settings->ui_.begin_confirmation();
        settings->ui_.overlays.emplace_back("settingsDirty");
        settings->rebuild();
        settings->paint_frame(false);
        const auto* covered = settings->scene_.find("account.password");
        const auto* covered_account = settings->scene_.find("account.account");
        const bool dots = covered && covered->layer == 0 && !covered->text.empty() &&
                          covered->text.find_first_not_of(L'\u25CF') == std::wstring::npos &&
                          covered_account && covered_account->text == win::widen(saved_account);
        if (!expect(dots && settings->scene_.paint_fields && !GetWindowTextLengthW(secret),
                    "previewMasksHiddenEditors", true)) return false;
        settings->ui_.overlays.pop_back();
        settings->rebuild();
        settings->paint_frame(false);
        const auto* open = settings->scene_.find("account.password");
        if (!expect(open && open->text.empty() && !settings->scene_.paint_fields &&
                    edit(*settings, "account.password") == secret && GetWindowTextLengthW(secret),
                    "dialogKeepsPasswordMasked", true)) return false;
    }
    {
        const HWND host = settings->hwnd_;
        const auto saved_scale = settings->canvas_.text_rendering_info().text_scale;
        RECT saved_bounds{};
        if (!expect(GetWindowRect(host, &saved_bounds) != FALSE, "keyboardSettingsBounds")) return false;
        SendMessageW(host, WM_ENTERSIZEMOVE, 0, 0);
        settings->canvas_.set_text_scale(2.25f);
        const auto bounds = CompactWindow::outer_size(host, static_cast<UINT>(settings->dpi_), CompactWindow::utility_width, 360);
        SetWindowPos(host, nullptr, 0, 0, bounds.cx, bounds.cy, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE);
        settings->rebuild();
        const auto focus_visible = [&](const char* id, bool visible) {
            const auto* target = settings->scene_.find(id);
            if (!target || GetFocus() != host || settings->interaction_.focused != id) return false;
            const auto box = settings->scene_.visible_rect(*target);
            const auto clip = settings->scene_.viewport(*target);
            if (!visible) return box.bottom <= clip.top;
            return box.top >= clip.top && box.bottom <= clip.bottom && box.left >= clip.left && box.right <= clip.right;
        };
        const auto press_key = [&](WPARAM key) {
            SendMessageW(host, WM_KEYDOWN, key, 1);
            SendMessageW(host, WM_KEYUP, key, 0);
        };
        const auto scroll_key = [&](WPARAM key) {
            BYTE original[256]{}, local[256]{};
            if (!GetKeyboardState(original)) return false;
            std::memcpy(local, original, sizeof(local));
            local[VK_CONTROL] = 0x80;
            if (!SetKeyboardState(local)) return false;
            press_key(key);
            return SetKeyboardState(original) != FALSE;
        };
        const auto masked = [&] {
            return !settings->ui_.show_password && SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0) != 0;
        };
        settings->set_focus("account.password", true);
        if (!expect(GetFocus() == secret && masked(), "focusMaskedEdit", true)) return false;
        SendMessageW(secret, WM_KEYDOWN, VK_TAB, 1);
        SendMessageW(host, WM_KEYUP, VK_TAB, 0);
        for (const WPARAM key : {VK_SPACE, VK_RETURN}) {
            if (!expect(focus_visible("account.show", true) && scroll_key(VK_END) &&
                        focus_visible("account.show", false) && !IsWindowVisible(secret), "scrollFocusedEyeOut", true)) return false;
            SendMessageW(host, WM_KEYDOWN, key, 1);
            if (!expect(masked(), "offscreenKeyMustNotReveal", true) ||
                !expect(focus_visible("account.show", true), "offscreenKeyReturnsFocus")) return false;
            SendMessageW(host, WM_KEYDOWN, key, (1LL << 30) | 1);
            SendMessageW(host, WM_KEYUP, key, 0);
            if (!expect(masked() && focus_visible("account.show", true), "heldKeyMustNotReveal", true)) return false;
            press_key(key);
            if (!expect(settings->ui_.show_password && !SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0),
                        "visibleKeyMayReveal", true)) return false;
            press_key(key);
            if (!expect(masked(), "visibleKeyRemasks", true)) return false;
        }
        press_key(VK_SPACE);
        if (!expect(!masked() && settings->ui_.show_password && scroll_key(VK_END) &&
                    !IsWindowVisible(secret) && masked() && scroll_key(VK_HOME) && masked(),
                    "scrollRemasksVisiblePassword", true)) return false;
        const auto viewport = settings->scene_.layers.front().viewport;
        const auto* password_widget = settings->scene_.find("account.password");
        const auto* show_widget = settings->scene_.find("account.show");
        if (!expect(password_widget && show_widget, "passwordPair")) return false;
        settings->scroll_by(settings->scene_.visible_rect(*password_widget).top - viewport.top + 1.f);
        if (!expect(!IsWindowVisible(secret) && masked(), "oneDipFieldClip", true)) return false;
        if (show_widget->rect.top >= password_widget->rect.top + 1.f &&
            !expect(focus_visible("account.show", true), "eyeVisibleWithoutEdit")) return false;
        press_key(VK_SPACE);
        if (!expect(focus_visible("account.show", true) && masked() && IsWindowVisible(secret),
                    "revealNeedsWholePasswordPair", true)) return false;
        const auto* password = settings->scene_.find("account.password");
        if (!expect(password != nullptr, "mousePasswordField")) return false;
        settings->scroll_by(settings->scene_.visible_rect(*password).top - viewport.top + 1.f);
        const auto* eye = settings->scene_.find("account.show");
        if (!expect(eye && !IsWindowVisible(secret), "clippedMousePassword", true)) return false;
        const auto rect = settings->scene_.visible_rect(*eye);
        const auto point = MAKELPARAM(static_cast<SHORT>((rect.left + rect.right) * .5f * settings->host_scale()),
                                     static_cast<SHORT>((rect.top + rect.bottom) * .5f * settings->host_scale()));
        SendMessageW(host, WM_LBUTTONDOWN, MK_LBUTTON, point);
        if (!expect(settings->interaction_.pressed == "account.show", "clippedMouseEyeHit")) return false;
        SendMessageW(host, WM_LBUTTONUP, 0, point);
        if (!expect(masked() && IsWindowVisible(secret) && settings->interaction_.pressed.empty(),
                    "mouseRevealRequiresVisibleEdit", true)) return false;
        {
            Microsoft::WRL::ComPtr<IRawElementProviderFragment> eye_node;
            Microsoft::WRL::ComPtr<IInvokeProvider> reveal_action;
            eye_node.Attach(settings->access_->retained_node_for_smoke("account.show"));
            if (!expect(eye_node && SUCCEEDED(eye_node.As(&reveal_action)) && reveal_action &&
                        SUCCEEDED(reveal_action->Invoke()) && SUCCEEDED(reveal_action->Invoke()) &&
                        settings->pending_activations_.size() == 2 && scroll_key(VK_END) && !IsWindowVisible(secret), "queuedEyeBeforeScroll", true)) return false;
            SendMessageW(host, kMsgActivateWidget, settings->presentation_, 0);
            if (!expect(masked() && settings->pending_activations_.empty() && IsWindowVisible(secret),
                        "queuedRevealRequiresVisibleEdit", true)) return false;
        }
        const auto blank = MAKELPARAM(2, static_cast<SHORT>((viewport.top + viewport.bottom) * settings->host_scale() / 2));
        if (!expect(!settings->scene_.hit(2.f / settings->host_scale(), HIWORD(blank) / settings->host_scale()),
                    "emptyClientMargin")) return false;
        SendMessageW(host, WM_LBUTTONDOWN, MK_LBUTTON, blank);
        SendMessageW(host, WM_LBUTTONUP, 0, blank);
        press_key(VK_SPACE);
        if (!expect(masked() && settings->interaction_.focused.empty(), "blankClickRetiresEye", true)) return false;
        settings->set_focus("account.password", true);
        settings->scroll_by(1.0e6f);
        if (!expect(focus_visible("account.password", false) && !IsWindowVisible(secret) &&
                    scroll_key(VK_HOME) && masked(), "returnMaskedField", true)) return false;
        press_key(VK_RETURN);
        if (!expect(GetFocus() == secret && edit(*settings, "account.password") == secret && masked(),
                    "nativeEditRegainsFocus", true)) return false;
        const auto password_length = GetWindowTextLengthW(secret);
        const auto draft_before_key = app_->draft_revision();
        SendMessageW(secret, EM_SETSEL, password_length, password_length);
        settings->scroll_by(1.0e6f);
        if (!expect(password_length > 0 && focus_visible("account.password", false),
                    "refocusSetup", true)) return false;
        SendMessageW(host, WM_KEYDOWN, VK_SPACE, 1);
        if (!expect(GetFocus() == secret && IsWindowVisible(secret) && masked(), "spaceRestoresEdit", true)) return false;
        SendMessageW(secret, WM_KEYDOWN, VK_SPACE, (1LL << 30) | 1);
        SendMessageW(secret, WM_CHAR, L' ', (1LL << 30) | 1);
        SendMessageW(secret, WM_KEYUP, VK_SPACE, 0);
        if (!expect(GetWindowTextLengthW(secret) == password_length && app_->draft_revision() == draft_before_key &&
                    masked(), "heldSpaceCannotChangePassword", true)) return false;
        SendMessageW(secret, WM_KEYDOWN, VK_SPACE, 1);
        SendMessageW(secret, WM_CHAR, L' ', 1);
        SendMessageW(secret, WM_KEYUP, VK_SPACE, 0);
        if (!expect(GetWindowTextLengthW(secret) == password_length + 1 && app_->snapshot().unsaved_changes &&
                    masked(), "freshSpaceStillEdits", true)) return false;
        app_->discard_draft();
        settings->rebuild();
        if (!expect(GetWindowTextLengthW(secret) == password_length && !app_->snapshot().unsaved_changes &&
                    masked(), "restoreEditedFixture", true)) return false;
        if (!expect(settings->app_->offline_smoke() && invoke(*settings, "settings.tab.1"), "keyboardProbeGroup")) return false;
        const auto original_probe = app_->snapshot().probe_mode;
        // 验证上下键可直接切换检测方式。
        const auto initial_choice = "probe.mode", other_choice = "probe.mode";
        settings->set_focus(initial_choice, true);
        if (!expect(focus_visible(initial_choice, true) && scroll_key(VK_END) &&
                    focus_visible(initial_choice, false), "scrollProbeOut")) return false;
        SendMessageW(host, WM_KEYDOWN, VK_DOWN, 1);
        if (!expect(focus_visible(initial_choice, true) && app_->snapshot().probe_mode == original_probe,
                    "arrowReturnsBeforeSelecting")) return false;
        SendMessageW(host, WM_KEYDOWN, VK_DOWN, (1LL << 30) | 1);
        SendMessageW(host, WM_KEYUP, VK_DOWN, 0);
        if (!expect(focus_visible(initial_choice, true) && app_->snapshot().probe_mode == original_probe,
                    "heldArrowCannotSelect")) return false;
        press_key(VK_DOWN);
        if (!expect(focus_visible(other_choice, true) && app_->snapshot().probe_mode != original_probe,
                    "nextArrowSelects")) return false;
        press_key(VK_UP);
        if (!expect(focus_visible(initial_choice, true) && app_->snapshot().probe_mode == original_probe &&
                    invoke(*settings, "settings.tab.0"), "restoreProbeGroup") ||
            !expect(invoke(*settings, "account.change"), "restoreAccountEditor")) return false;
        settings->canvas_.set_text_scale(saved_scale);
        SetWindowPos(host, nullptr, saved_bounds.left, saved_bounds.top, saved_bounds.right - saved_bounds.left,
                     saved_bounds.bottom - saved_bounds.top, SWP_NOACTIVATE | SWP_NOZORDER);
        SendMessageW(host, WM_EXITSIZEMOVE, 0, 0);
        settings->scroll_by(-1.0e6f);
    }
    wchar_t restored_account[257]{};
    GetWindowTextW(field, restored_account, 257);
    if (!expect(win::widen(saved_account) == restored_account && !app_->snapshot().unsaved_changes, "discardDraft", true) ||
        !expect(SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0) != 0, "passwordMask", true) ||
        !expect(invoke(*settings, "account.show") && !SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0), "passwordReveal", true) ||
        !expect(settings->ui_.show_password, "visiblePasswordState")) return false;
    reveal.Reset();
    old_reveal.Reset();
    reveal.Attach(settings->access_->retained_node_for_smoke("account.show"));
    if (!expect(reveal && SUCCEEDED(reveal.As(&old_reveal)), "holdHidePasswordProvider")) return false;
    settings->interaction_.pressed = "account.show";
    if (!expect(invoke(*settings, "account.show") && !settings->ui_.show_password &&
                settings->interaction_.pressed.empty() && FAILED(old_reveal->Invoke()) &&
                settings->pending_activations_.empty() && SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0),
                "oldHideCannotReveal", true) ||
        !expect(invoke(*settings, "account.show") && settings->ui_.show_password, "revealBeforeDeactivate")) return false;
    SendMessageW(settings->hwnd_, WM_ACTIVATE, WA_INACTIVE, 0);
    if (!expect(!settings->ui_.show_password && SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0), "remaskOnDeactivate", true) ||
        !expect(invoke(*settings, "account.show") && !SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0), "revealAfterDeactivate", true) ||
        !expect(invoke(*settings, "settings.tab.1") && settings->ui_.settings_tab == 1, "openDetection") ||
        !expect(fits(), "detectionFitsWithoutScrollbar") ||
        !expect(!settings->ui_.show_password && !IsWindowVisible(secret) && !GetWindowTextLengthW(secret), "secretCleared", true)) return false;
    if (exercise_animation() && settings->offline_smoke_ && settings->app_->offline_smoke()) {
        wchar_t capture[2]{};
        const bool glass = GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_SETTINGS_FILM", capture, 2) == 1 && capture[0] == L'1';
        if (glass) {
            settings->keyboard_cues_ = false;
            settings->transparency_allowed_ = true;
            settings->update_popup_backdrop();
            SetWindowPos(settings->hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
        }
        settings->exercise_controls_ = true;
        RECT fixed_frame{};
        if (!GetWindowRect(settings->hwnd_, &fixed_frame)) return false;
        const auto stationary = [&] {
            RECT frame{};
            return GetWindowRect(settings->hwnd_, &frame) && EqualRect(&frame, &fixed_frame);
        };
        RECT previous = fixed_frame;
        int height_samples = 0;
        bool turning_height = false;
        const auto change = [&](int tab) {
            if (!GetWindowRect(settings->hwnd_, &previous)) return false;
            fixed_frame = previous;
            height_samples = 0;
            if (!invoke(*settings, "settings.tab." + std::to_string(tab)) || settings->ui_.settings_tab != tab) return false;
            const auto host = settings->hwnd_;
            MONITORINFO monitor{};
            monitor.cbSize = sizeof monitor;
            if (!GetMonitorInfoW(MonitorFromWindow(host, MONITOR_DEFAULTTONEAREST), &monitor)) return false;
            const auto dpi = GetDpiForWindow(host);
            const auto needed = compact_content_height(settings->scene_, settings->ui_, true);
            const auto size = CompactWindow::outer_size(host, dpi, CompactWindow::utility_width, needed);
            fixed_frame.bottom = fixed_frame.top + size.cy;
            fixed_frame = CompactWindow::fit(fixed_frame, monitor.rcWork, MulDiv(CompactWindow::inset, dpi, 96));
            turning_height = !EqualRect(&previous, &fixed_frame) && settings->control_motion_allowed();
            if (!turning_height) return stationary();
            RECT current{};
            return settings->compact_window_.resizing() && GetWindowRect(host, &current) && EqualRect(&current, &previous);
        };
        const auto in_transit = [&] {
            RECT current{};
            if (!GetWindowRect(settings->hwnd_, &current) || current.left != fixed_frame.left ||
                current.right != fixed_frame.right) return false;
            const auto toward = [](LONG before, LONG now, LONG target) {
                return now >= std::min(before, target) && now <= std::max(before, target);
            };
            const auto height = [](RECT r) { return r.bottom - r.top; };
            if (!toward(previous.top, current.top, fixed_frame.top) ||
                !toward(height(previous), height(current), height(fixed_frame))) return false;
            if (height(current) != height(previous) && !EqualRect(&current, &fixed_frame)) ++height_samples;
            previous = current;
            return settings->compact_window_.resizing() || stationary();
        };
        const auto settle = [&](int tab, bool reverse) {
            using Clock = std::chrono::steady_clock;
            const auto start = Clock::now();
            if (!change(tab)) return false;
            bool moved = settings->control_motion_.turning();
            for (;;) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
                if (elapsed > 2000 || !in_transit() || !IsWindowVisible(settings->hwnd_)) return false;
                const bool turning = settings->control_motion_.turning();
                moved |= turning;
                if (reverse && elapsed >= 65) return change(1) && in_transit();
                if (!turning && !settings->edits_waiting_ && !settings->compact_window_.animating()) {
                    RECT r{};
                    GetClientRect(settings->hwnd_, &r);
                    std::fprintf(stdout, "tab=%d size=%ldx%ld motion=%d heightSteps=%d elapsed=%lld ms\n",
                                 tab, r.right, r.bottom, int(moved), height_samples, static_cast<long long>(elapsed));
                    return !reverse && stationary() && (!turning_height || height_samples > 0) &&
                           settings->ui_.settings_tab == tab;
                }
                if (!pump_animation()) return false;
            }
        };
        const auto toggle_guard = [&](bool expand) {
            const auto& scene = settings->scene_;
            const auto* anchor = scene.find("settings.automatic");
            if (!anchor) return false;
            const float top = scene.visible_rect(*anchor).top;
            const auto* button = scene.find("settings.guard.disclosure");
            if (!button) return false;
            const float button_top = scene.visible_rect(*button).top;
            const float height = settings->height_dip();
            float previous = height;
            int steps = 0;
            const double deadline = motion_clock() + 2.;
            if (!invoke(*settings, "settings.guard.disclosure") || settings->ui_.settings_guard_expanded != expand ||
                (scene.find("status.campusVerification") != nullptr) != expand) return false;
            // 第一帧就检查。等窗口长高后，滚动位置会被重新限制，掩盖展开时的跳动。
            for (;;) {
                const auto* row = scene.find("settings.automatic");
                const auto* disclosure = scene.find("settings.guard.disclosure");
                const float current = settings->height_dip();
                if (!disclosure || std::abs(scene.visible_rect(*disclosure).top + disclosure->look.dy - button_top) > .5f ||
                    (expand ? current < previous : current > previous)) return false;
                if (current != previous) ++steps;
                previous = current;
                if (!row || settings->control_motion_.turning() || settings->compact_window_.revealing_tool() ||
                    std::abs(scene.visible_rect(*row).top + row->look.dy - top) > .5f ||
                    std::abs(row->look.dx) > .5f || row->look.alpha < .99f) return false;
                if (!settings->compact_window_.animating()) {
                    std::printf("guard expand=%d height=%.1f->%.1f steps=%d scroll=%.1f\n", int(expand),
                                height, current, steps, scene.layers.front().scroll);
                    return true;
                }
                if (motion_clock() > deadline || !pump_animation()) return false;
            }
        };
        bool guard_checked = false;
        for (int tab : {0, 2, 1, 2, 0, 1}) {
            if (!expect(settle(tab, false), "liveSettingsTransition")) return false;
            if (tab == 0 && !settings->scene_.find("account.password") &&
                !expect(fits(), "savedAccountFitsWithoutScrollbar")) return false;
            if (tab == 0 && !guard_checked) {
                if (!expect(toggle_guard(true), "guardOpensInPlace") ||
                    !expect(toggle_guard(false), "guardClosesInPlace")) return false;
                guard_checked = true;
            }
            if (glass) {
                RECT frame{};
                GetWindowRect(settings->hwnd_, &frame);
                std::printf("glassTab=%d left=%ld top=%ld w=%ld h=%ld blur=%d\n", tab, frame.left, frame.top,
                    frame.right - frame.left, frame.bottom - frame.top, int(settings->untinted_blur_));
                std::fflush(stdout);
                const double until = motion_clock() + .30;
                while (motion_clock() < until) if (!pump_animation()) return false;
                if (tab == 2) {
                    settings->scroll_by(1.e6f);
                    if (!stationary()) return false;
                    const double end = motion_clock() + .36;
                    while (motion_clock() < end) if (!pump_animation()) return false;
                    settings->scroll_by(-1.e6f);
                }
            }
        }
        if (glass) {
            SetWindowPos(settings->hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
            settings->refresh_transparency();
            settings->update_popup_backdrop();
        }
        if (settings->control_motion_allowed() && !expect(settle(0, true), "midTurnReverse")) return false;
        settings->set_focus("internet.url", true);
        if (!expect(edit(*settings, "internet.url") && GetFocus() == edit(*settings, "internet.url"),
                    "midTurnEditFocus", true)) return false;
        const auto url = edit(*settings, "internet.url");
        const auto original_url = settings->ui_.internet_url;
        SendMessageW(url, WM_CHAR, L'x', 1);
        if (!expect(settings->ui_.internet_url.size() == original_url.size() + 1 &&
                    !settings->scene_.paint_fields && GetWindowTextLengthW(url) == int(original_url.size() + 1),
                    "midTurnEditFirstCharacter", true) ||
            !expect(SetWindowTextW(url, original_url.c_str()) && settings->ui_.internet_url == original_url,
                    "midTurnRestoresInput", true)) return false;
        settings->exercise_controls_ = false;
        settings->stop_control_motion();
        settings->compact_window_.stop_animation(settings->hwnd_);
        settings->rebuild();
    }
    const auto return_from_tool = [&](const char* key, const char* action, const char* close_action) {
        settings->set_focus(action, true);
        if (!invoke(*settings, action)) return false;
        const auto it = tools_.find(key);
        if (it == tools_.end() || !it->second || !it->second->host_interactive()) return false;
        auto& opened = *it->second;
        if (opened.tool_return_.window != settings->hwnd_ || opened.tool_return_.focus != action) return false;
        if (close_action) {
            MSG close{};
            if (!invoke(opened, close_action) ||
                !PeekMessageW(&close, opened.hwnd_, kClosePresentation, kClosePresentation, PM_REMOVE)) return false;
            DispatchMessageW(&close);
        } else if (!opened.on_key(VK_ESCAPE)) return false;
        return !IsWindowVisible(opened.hwnd_) && !opened.tool_return_.window && settings->host_interactive() &&
               GetActiveWindow() == settings->hwnd_ && GetFocus() == settings->hwnd_ &&
               settings->interaction_.focused == action;
    };
    if (!expect(return_from_tool("proxyAssistant", "settings.proxyAssistant", "proxy.done"),
                "directDoneRestoresSettingsFocus")) return false;
    settings->set_focus("internet.url", true);
    auto url = edit(*settings, "internet.url");
    if (!expect(url && SetWindowTextW(url, L"example.invalid") && settings->ui_.internet_url == L"example.invalid", "urlEdit", true) ||
        !expect(settings->scene_.find("settings.close") != nullptr, "missingToolClose")) return false;
    {
        ExitDialogScope lock(*this);
        open_tool("help", "help");
        SendMessageW(settings->hwnd_, WM_CLOSE, 0, 0);
        SendMessageW(hwnd_, WM_CLOSE, 0, 0);
        SendMessageW(url, WM_SETTEXT, 0, reinterpret_cast<LPARAM>(L"replaced.invalid"));
        wchar_t value[64]{};
        GetWindowTextW(url, value, 64);
        if (!expect(!IsWindowEnabled(settings->hwnd_) && !host_interactive() && !settings->host_interactive(),
                "exitLocksAllEditors", true) ||
            !expect(std::wstring_view(value) == L"example.invalid" && settings->ui_.internet_url == value,
                "exitBlocksEditWrite", true) ||
            !expect(!tools_.contains("help") && has_open_work(), "exitBlocksToolLaunch")) return false;
    }
    if (!expect(settings->host_interactive() && settings->ui_.internet_url == L"example.invalid" &&
            has_unsaved_input() && !has_open_work(), "exitCancelRestoresEditors", true)) return false;
    settings->set_focus("internet.url", true);
    SendMessageW(url, WM_KEYDOWN, VK_ESCAPE, static_cast<LPARAM>(1) << 30);
    if (!expect(GetFocus() == url && settings->host_interactive() && host_focus().empty(), "ignoreHeldEscape", true)) return false;
    auto& page = settings->scene_.layers.front();
    page.content_height += 800;
    settings->scroll_by(800);
    if (!expect(!IsWindowVisible(url) && GetFocus() == settings->hwnd_, "scrollTransfersEditFocus", true)) return false;
    page.scroll = 0;
    settings->rebuild();
    settings->set_focus("internet.url", true);
    SendMessageW(url, EM_SETSEL, 2, 8);
    const auto bounds = settings->scene_.visible_rect(*settings->scene_.find("settings.close"));
    const auto scale = settings->host_scale();
    const auto point = MAKELPARAM(static_cast<SHORT>(std::round((bounds.left + bounds.right) * scale / 2)),
                                 static_cast<SHORT>(std::round((bounds.top + bounds.bottom) * scale / 2)));
    const auto builds = settings->smoke_scene_builds_;
    for (int cycle = 0; cycle < 200; ++cycle) {
        SendMessageW(settings->hwnd_, WM_MOUSEMOVE, 0, point);
        SendMessageW(settings->hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, point);
        if (settings->interaction_.hovered != "settings.close" || settings->interaction_.pressed != "settings.close" ||
            GetCapture() != settings->hwnd_) { result.failure = "pressTracking"; return false; }
        if (cycle % 4 == 0) SendMessageW(settings->hwnd_, WM_CANCELMODE, 0, 0);
        if (cycle % 4 == 1) SendMessageW(url, WM_KEYDOWN, VK_ESCAPE, 0);
        if (cycle % 4 == 2) ReleaseCapture();
        if (cycle % 4 == 3) SendMessageW(settings->hwnd_, WM_LBUTTONUP, 0, MAKELPARAM(1, 1));
        SendMessageW(settings->hwnd_, WM_MOUSELEAVE, 0, 0);
        if (settings->smoke_scene_builds_ != builds || !settings->interaction_.pressed.empty() ||
            !settings->interaction_.hovered.empty() || GetCapture() == settings->hwnd_ ||
            GetFocus() != url || SendMessageW(url, EM_GETSEL, 0, 0) != MAKELONG(2, 8) ||
            !IsWindowVisible(url) || GetWindowTextLengthW(url) != 15 || settings->ui_.internet_url != L"example.invalid") {
            result.failure = "pressCancellation"; return false;
        }
        ++result.press_cycles;
    }
    if (!expect(SetWindowTextW(url, L"") && settings->ui_.internet_url.empty(), "urlClear", true) ||
        !expect(invoke(*settings, "settings.tab.2") && settings->ui_.settings_tab == 2, "openGeneral")) return false;
    {
        auto& ui = settings->ui_;
        if (!expect(settings->offline_smoke_ && !settings->ctx_->install_update && !updates_, "updateServiceIsolated")) return false;
        RECT original{};
        const auto* initial = settings->scene_.find("settings.updates.status");
        if (!initial) return false;
        const auto version_text = initial->text;
        const auto height = compact_content_height(settings->scene_, ui, true);
        if (!GetWindowRect(settings->hwnd_, &original)) return false;
        bool stable = true;
        for (const auto* message : {"update.testSent", "update.testShown", "update.testBusy", "update.testFailed", ""}) {
            if (*message) settings->show_test_result(message);
            else SendMessageW(settings->hwnd_, WM_TIMER, test_result_timer, 0);
            RECT frame{};
            if (!GetWindowRect(settings->hwnd_, &frame)) return false;
            const auto measured = compact_content_height(settings->scene_, ui, true);
            const auto* status = settings->scene_.find("settings.updates.status");
            const auto* feedback = settings->scene_.find("settings.updates.testResult");
            stable = stable && measured == height && EqualRect(&original, &frame) && status &&
                     status->text == version_text && (*message ? feedback && feedback->live : !feedback);
        }
        if (!expect(stable, "testNoticeWindowBounds")) return false;
        const auto installed = std::make_shared<bool>(false);
        settings->ctx_->install_update = [installed](const std::wstring&, std::uint64_t) { *installed = true; };
        ui.update_available = ui.update_can_install = true;
        ui.update_version = L"1.2.99";
        ui.update_notes = L"Offline release notes";
        ui.update_offer_id = 1;
        settings->rebuild();
        constexpr auto action = "settings.updates.install";
        settings->set_focus(action, true);
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> node;
        Microsoft::WRL::ComPtr<IInvokeProvider> retained;
        node.Attach(settings->access_->retained_node_for_smoke(action));
        if (!expect(node && SUCCEEDED(node.As(&retained)) && retained && SUCCEEDED(retained->Invoke()) &&
                    !settings->pending_activations_.empty(), "queueUpdateOffer")) return false;
        settings->interaction_.pressed = action;
        ++ui.update_offer_id;
        settings->rebuild();
        if (!expect(settings->scene_.find(action) && settings->pending_activations_.empty() &&
                    settings->interaction_.pressed.empty() && FAILED(retained->Invoke()) && !*installed,
                    "retireSameVersionUpdateOffer")) return false;
        settings->ctx_->install_update = {};
        ui.update_available = ui.update_can_install = false;
        ui.update_version.clear();
        ui.update_notes.clear();
        ui.update_offer_id = 0;
        settings->rebuild();
    }
    settings->scroll_by(1.e6f);
    const auto* last_action = settings->scene_.find("settings.uninstall");
    if (!expect(last_action && settings->scene_.visible_rect(*last_action).bottom <=
                settings->scene_.viewport(*last_action).bottom + 1, "generalLastActionReachable")) return false;
    settings->scroll_by(-1.e6f);
    if (!expect(return_from_tool("help", "settings.help", nullptr), "helpEscRestoresSettingsFocus") ||
        !expect(return_from_tool("about", "settings.about", "about.close"), "aboutCloseRestoresSettingsFocus"))
        return false;
    navigate_compact("showRecords");
    SetFocus(settings->hwnd_);
    OfflineExportFixture::publish(*app_, "records.exportFailed");
    refresh_windows();
    if (!expect(settings->smoke_export_announcements_ == 1 &&
                readable_feedback(*settings->access_, "settings.export.feedback", T("records.exportFailed")),
                "settingsExportLive")) return false;
    refresh_windows();
    if (!expect(readable_feedback(*access_, "records.feedback", T("records.exportFailed")) &&
                smoke_export_announcements_ == 1 && settings->smoke_export_announcements_ == 1,
                "sharedExportAnnouncedOnce")) return false;
    if (!expect(invoke(*settings, "settings.tab.0") && settings->ui_.settings_tab == 0 &&
                invoke(*settings, "account.change"), "openLogin")) return false;
    SetFocus(edit(*settings, "account.account"));
    OfflineExportFixture::publish(*app_, "records.exportCancelled");
    refresh_windows();
    if (!expect(!settings->scene_.find("settings.export.feedback") && settings->smoke_export_announcements_ == 1 &&
                readable_feedback(*access_, "records.feedback", T("records.exportCancelled")) &&
                smoke_export_announcements_ == 2, "exportFallsBackToHistory")) return false;
    navigate_compact("home");
    OfflineExportFixture::publish(*app_, "");
    refresh_windows();
    if (!expect(smoke_export_announcements_ == 2 && settings->smoke_export_announcements_ == 1,
                "emptyExportSilent") ||
        !expect(edit(*settings, "account.password") == secret && SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0), "remaskedPassword", true) ||
        !expect(settings->on_key(VK_ESCAPE) && IsWindowVisible(settings->hwnd_) &&
                settings->scene_.find("account.change") && !settings->scene_.find("account.password"),
                "escapeClosesAccountEditor") ||
        !expect(invoke(*settings, "settings.guard.disclosure") && settings->ui_.settings_guard_expanded &&
                settings->on_key(VK_ESCAPE) && settings->host_interactive() && !settings->ui_.settings_guard_expanded &&
                settings->interaction_.focused == "settings.guard.disclosure" && GetFocus() == settings->hwnd_,
                "guardEscRestoresDisclosure") ||
        !expect(settings->on_key(VK_ESCAPE) && !IsWindowVisible(settings->hwnd_), "closeSettings") ||
        !expect(!GetWindowTextLengthW(secret) && !GetWindowTextLengthW(field), "hiddenEditorsEmpty", true)) return false;
    settings = tool("settings", "account");
    if (!expect(settings && !has_unsaved_input(), "reopenCleanSettings")) return false;
    {
        const auto switch_dirty = [&](WPARAM arrow) {
            settings->set_focus("settings.tab.0", true);
            return settings->on_key(arrow) && settings->ui_.settings_tab == 0 &&
                   settings->ui_.overlays.size() == 1 && settings->ui_.overlays.back() == "settingsDirty" &&
                   settings->interaction_.focused == "settings.dirty.cancel";
        };
        const auto confirm_tab = [&](const char* choice, int tab) {
            settings->set_focus(choice, true);
            if (settings->interaction_.focused != choice || settings->in_action_) return false;
            // Match activate(): defer rebuilding until both the confirmation and the page change finish.
            settings->in_action_ = true;
            const bool chosen = invoke(*settings, choice);
            settings->in_action_ = false;
            if (std::exchange(settings->rebuild_requested_, false)) settings->rebuild();
            return chosen && !app_->snapshot().unsaved_changes && settings->ui_.overlays.empty() &&
                   settings->ui_.settings_tab == tab && GetFocus() == settings->hwnd_ &&
                   settings->interaction_.focused == "settings.tab." + std::to_string(tab);
        };
        const auto return_to_editor = [&](WPARAM arrow) {
            return settings->on_key(arrow) && settings->ui_.settings_tab == 0 &&
                   settings->interaction_.focused == "settings.tab.0" &&
                   invoke(*settings, "account.change") && edit(*settings, "account.account") == field;
        };
        if (!expect(settings->offline_smoke_ && app_->offline_smoke() && settings->app_ == app_ &&
                    edit(*settings, "account.account") == field && SetWindowTextW(field, L"offline-tabs") &&
                    switch_dirty(VK_RIGHT), "dirtyAccountArrowOpensConfirmation", true) ||
            !expect(settings->on_key(VK_ESCAPE) && settings->interaction_.focused == "settings.tab.0" &&
                    app_->snapshot().unsaved_changes, "cancelReturnsToLoginTab") ||
            !expect(switch_dirty(VK_RIGHT) && confirm_tab("settings.dirty.discard", 1) &&
                    app_->draft().account == saved_account, "discardFocusesDetectionTab") ||
            !expect(return_to_editor(VK_LEFT) && SetWindowTextW(field, L"offline-tabs") &&
                    switch_dirty(VK_LEFT), "discardKeepsArrowNavigation", true) ||
            !expect(confirm_tab("settings.dirty.save", 2) && app_->draft().account == "offline-tabs",
                    "saveFocusesGeneralTab") ||
            !expect(return_to_editor(VK_RIGHT) && SetWindowTextW(field, win::widen(saved_account).c_str()) &&
                    switch_dirty(VK_RIGHT) && confirm_tab("settings.dirty.save", 1) &&
                    return_to_editor(VK_LEFT) && app_->draft().account == saved_account,
                    "saveKeepsArrowNavigationAndRestoresFixture", true)) return false;
    }
    if (exercise_animation() && settings->offline_smoke_ && settings->app_->offline_smoke()) {
        settings->exercise_controls_ = true;
        const auto open_name = [&](bool wifi) {
            settings->ui_.begin_network_edit("fixture", wifi, L"");
            settings->open_overlay(wifi ? "wifiName" : "memoryRename");
        };
        const auto waiting = [&] {
            return settings->scene_.dialog_in < 1 && settings->edits_waiting_ &&
                   !edit(*settings, "memory.name") && !IsWindowVisible(secret);
        };
        open_name(false);
        if (settings->control_motion_allowed() && !expect(waiting(), "sheetHidesMovingEdit", true)) return false;
        settings->set_focus("memory.name", true);
        auto* input = edit(*settings, "memory.name");
        if (!expect(input && GetFocus() == input && settings->scene_.dialog_in == 1,
                    "movingSheetAcceptsFocus", true)) return false;
        SendMessageW(input, WM_CHAR, 'z', 1);
        if (!expect(settings->ui_.network_name_draft == L"z" && GetWindowTextLengthW(input) == 1,
                    "movingSheetAcceptsFirstKey", true) ||
            !expect(invoke(*settings, "memory.nameCancel") && !GetWindowTextLengthW(input),
                    "cancelSheetReleasesEdit", true)) return false;
        open_name(false);
        if (!expect(invoke(*settings, "memory.nameCancel") && !IsWindowVisible(input),
                    "earlyCancelNeverShowsEditor", true)) return false;
        open_name(true);
        const auto deadline = motion_clock() + 2.;
        while (settings->edits_waiting_ || settings->scene_.dialog_in < 1) {
            if (!pump_animation() || motion_clock() > deadline) return expect(false, "sheetEditorStalled");
            if (settings->scene_.dialog_in < 1 && !waiting()) return expect(false, "sheetEditorOutOfStep");
        }
        if (!expect(edit(*settings, "memory.name") == input && !GetWindowTextLengthW(input) &&
                    settings->edit_labels_.at("memory.name") == T("wifiRecovery.windows.manualSSID"),
                    "sheetReopenUsesNewField", true) ||
            !expect(invoke(*settings, "memory.nameCancel") && !settings->ui_.network_edit_pending() &&
                    !settings->scene_.find("memory.nameCancel"), "sheetExitDropsActions")) return false;
        if (settings->control_motion_allowed()) {
            if (!expect(settings->sheet_exit_ && !edit(*settings, "account.password") &&
                std::none_of(settings->sheet_exit_->image.widgets.begin(), settings->sheet_exit_->image.widgets.end(),
                    [](const Widget& w) { return w.action || w.step || w.secret || w.focusable || !w.id.empty() ||
                        (w.kind == Kind::field && !w.text.empty()); }), "sheetExitIsPaintOnly")) return false;
            const auto until = motion_clock() + 1.;
            float last = 1;
            while (settings->sheet_exit_ || settings->edits_waiting_) {
                if (!pump_animation() || motion_clock() > until) return expect(false, "sheetExitStalled");
                if (!settings->sheet_exit_) continue;
                const auto alpha = settings->sheet_exit_->image.dialog_in;
                if (alpha > last || edit(*settings, "account.password")) return expect(false, "sheetExitContinuity");
                last = alpha;
            }
            if (!expect(last < .9f, "sheetExitInterpolated")) return false;
        }
        if (!expect(edit(*settings, "account.password") == secret &&
                    !settings->ui_.show_password && !settings->ui_.network_edit_pending(),
                    "sheetRestoresAccountEditors", true)) return false;
        settings->exercise_controls_ = false;
        settings->stop_control_motion();
        settings->rebuild();
    }
    if (!expect(invoke(*settings, "account.show") && settings->ui_.show_password &&
                !SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0), "revealBeforeNameSheet", true)) return false;
    settings->ui_.begin_network_edit("fixture", false, L"alias");
    settings->open_overlay("memoryRename");
    if (!expect(!settings->ui_.show_password && !IsWindowVisible(secret) && !GetWindowTextLengthW(secret),
                "sheetClearsRevealedPassword", true) ||
        !expect(invoke(*settings, "memory.nameCancel") && edit(*settings, "account.password") == secret &&
                !settings->ui_.show_password && SendMessageW(secret, EM_GETPASSWORDCHAR, 0, 0),
                "sheetReturnRemasksPassword", true)) return false;
    settings->ui_.begin_network_edit("fixture", false, L"alias");
    settings->open_overlay("memoryRename");
    const auto alias = edit(*settings, "memory.name");
    if (!expect(alias && !has_unsaved_input() && GetWindowTextLengthW(alias) == 5,
                "cleanNetworkNameDoesNotBlockExit", true) ||
        !expect(SetWindowTextW(alias, L"") && settings->ui_.network_edit_pending() && has_unsaved_input(),
                "emptyDraftBlocksExit", true)) return false;
    SendMessageW(settings->hwnd_, WM_CLOSE, 0, 0);
    if (!expect(!IsWindowVisible(settings->hwnd_) && has_unsaved_input(), "hiddenSettingsKeepDraft")) return false;
    settings = tool("settings", "account");
    if (!expect(settings && settings->ui_.network_edit_pending() && settings->ui_.network_name_id == "fixture" &&
        settings->ui_.network_name_draft.empty() && edit(*settings, "memory.name") &&
        !GetWindowTextLengthW(edit(*settings, "memory.name")), "restoreEmptyNetworkName", true) ||
        !expect(invoke(*settings, "memory.nameCancel") && !has_unsaved_input(), "discardRestoredDraft")) return false;
    settings->close_tool();
    ui_.auto_login_prompt = ui_.home_enable_after_save = true;
    ui_.begin_home_area(app_->snapshot());
    const auto saved_area = ui_.home_form_area;
    ui_.home_form_area = saved_area == CampusArea::teaching ? CampusArea::dormitory : CampusArea::teaching;
    if (!expect(has_unsaved_input(), "areaOnlyDraftBlocksExit")) return false;
    const auto pending_area = ui_.home_form_area;
    const auto before_review = app_->snapshot();
    const auto reviewing = [&] {
        const auto* area = scene_.find("guard.area");
        const auto now = app_->snapshot();
        return ui_.auto_login_prompt && ui_.home_enable_after_save && !ui_.show_password &&
            ui_.home_area_pending(now) && ui_.home_form_area == pending_area &&
            area && area->name.find(T("area." + std::string(to_string(pending_area)) + ".title")) != area->name.npos &&
            now.area == saved_area && now.mode == before_review.mode && now.generation == before_review.generation &&
            !now.unsaved_changes && !now.busy;
    };
    rebuild();
    if (!expect(before_review.mode == MonitoringMode::manual && before_review.has_saved &&
                on_key(VK_ESCAPE) && invoke(*this, "home.autoLogin") && reviewing(),
                "reviewPendingAreaFromPanel")) return false;
    if (!expect(on_key(VK_ESCAPE), "deferAreaBeforeOpeningSettings")) return false;
    settings = tool("settings", "account");
    if (!expect(settings && invoke(*settings, "settings.automatic") && !IsWindowVisible(settings->hwnd_) &&
                reviewing(), "reviewPendingAreaFromSettings")) return false;
    ui_.home_form_area = saved_area;
    if (!expect(!has_unsaved_input(), "unchangedAreaPermitsExit")) return false;
    ++ui_.home_form_generation;
    rebuild();
    const auto home_password = edits_.find("account.password");
    reveal.Reset();
    old_reveal.Reset();
    reveal.Attach(access_->retained_node_for_smoke("account.show"));
    if (!expect(home_password != edits_.end() && reveal && SUCCEEDED(reveal.As(&old_reveal)) && old_reveal &&
                SUCCEEDED(old_reveal->Invoke()) && !pending_activations_.empty(), "queueHomeReveal")) return false;
    const auto home_secret = home_password->second;
    SendMessageW(hwnd_, WM_ACTIVATE, WA_INACTIVE, 0);
    if (!expect(pending_activations_.empty() && FAILED(old_reveal->Invoke()) && !ui_.show_password &&
                SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0), "retireHomeRevealOnBlur", true)) return false;
    SendMessageW(hwnd_, WM_ACTIVATE, WA_ACTIVE, 0);
    if (!expect(FAILED(old_reveal->Invoke()) && pending_activations_.empty() &&
                invoke(*this, "account.show") && !SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0),
                "homeOnlyFreshRevealAllowed", true)) return false;
    SendMessageW(hwnd_, WM_ACTIVATE, WA_INACTIVE, 0);
    if (!expect(!ui_.show_password && SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0),
                "remaskHomePasswordOnBlur", true)) return false;
    auto draft = edit(*this, "account.account");
    if (!expect(draft && SetWindowTextW(draft, L"offline-edit") && app_->snapshot().unsaved_changes, "draftChange", true)) return false;
    set_focus("account.password", true);
    if (!expect(SetWindowTextW(home_secret, L"offline-draft") && invoke(*this, "account.show") &&
                !SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0), "revealDraftBeforeLater", true)) return false;
    const auto pending_draft = app_->draft_revision();
    if (!expect(invoke(*this, "account.later") && !ui_.auto_login_prompt && !ui_.show_password && has_unsaved_input() &&
                !GetWindowTextLengthW(draft) && !GetWindowTextLengthW(home_secret) &&
                !SendMessageW(home_secret, EM_CANUNDO, 0, 0) && SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0),
                "laterClearsNativeInputsOnly", true) ||
        !expect(invoke(*this, "home.accountDraft") && ui_.auto_login_prompt && !ui_.show_password &&
                app_->draft_revision() == pending_draft && GetWindowTextLengthW(home_secret) == 13 &&
                SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0), "laterReopensMaskedDraft", true)) return false;
    set_focus("account.account", true);
    const auto* line = scene_.find("home.signal");
    if (!expect(line && scene_.signal_input, "signalDuringEdit")) return false;
    const auto strip = scene_.visible_rect(*line);
    const auto on_signal = MAKELPARAM(static_cast<SHORT>((strip.left + strip.right) * host_scale() / 2),
                                     static_cast<SHORT>((strip.top + strip.bottom) * host_scale() / 2));
    SendMessageW(hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, on_signal);
    if (!expect(signal_down_ && GetCapture() == hwnd_ && GetFocus() == draft, "dragWhileEditing")) return false;
    SendMessageW(draft, WM_KEYDOWN, VK_ESCAPE, 0);
    if (!expect(!signal_down_ && GetCapture() != hwnd_ && ui_.auto_login_prompt &&
                app_->snapshot().unsaved_changes, "escapeCancelsDragFirst", true) ||
        !expect(on_key(VK_ESCAPE) && !ui_.auto_login_prompt && app_->snapshot().unsaved_changes &&
                app_->draft().account == "offline-edit" && app_->draft_revision() == pending_draft &&
                !GetWindowTextLengthW(draft) && !GetWindowTextLengthW(home_secret) &&
                SendMessageW(home_secret, EM_GETPASSWORDCHAR, 0, 0), "escapeRetainsDraft", true)) return false;
    app_->discard_draft();
    rebuild();
    open_tool("settings", "account");
    initial_guide_ = true;
    show_from_shell(true);
    if (!expect(!initial_guide_ && !IsWindowVisible(settings->hwnd_) && current_tutorial() == this &&
        tutorial_ && tutorial_->host_interactive() && !scene_.find("tutorial.next") &&
        !IsWindowVisible(hwnd_) && !popup_.ready() && !ui_.auto_login_prompt, "guideInitialCallout")) return false;
    const auto tray_only = [&] {
        RECT note{};
        const auto icon = guide_tray_anchor();
        return tray_guide() && !IsWindowVisible(hwnd_) && !IsWindowVisible(settings->hwnd_) && !ui_.anchored &&
               !popup_.ready() && tutorial_ && tutorial_->host_interactive() && EqualRect(&icon, &tutorial_->anchor_) &&
               GetWindowRect(tutorial_->host_window(), &note) && !IntersectRect(&note, &note, &icon);
    };
    if (!expect(tray_only(), "guideOnlyAtTray")) return false;
    const auto hit_note = [](MainWindow& host, const char* key) {
        if (!host.tutorial_ || !host.tutorial_->host_interactive()) return false;
        auto& note = *host.tutorial_;
        const auto& page = note.host_scene();
        const auto* item = page.find(key);
        if (!item || !item->action || !item->enabled) return false;
        note.host_set_focus(key);
        const auto r = page.visible_rect(*item);
        const auto xy = MAKELPARAM(std::lround(.5f * (r.left + r.right) * note.host_scale()),
                                   std::lround(.5f * (r.top + r.bottom) * note.host_scale()));
        SendMessageW(note.host_window(), WM_LBUTTONDOWN, MK_LBUTTON, xy);
        SendMessageW(note.host_window(), WM_LBUTTONUP, 0, xy);
        return true;
    };
    SendMessageW(hwnd_, kMsgTray, 0, NIN_SELECT);
    if (!expect(IsWindowVisible(hwnd_) && ui_.anchored && ui_.tutorial_step == guide_step("panel") && tutorial_->host_interactive(),
                "guideFromTray")) return false;
    if (!expect(hit_note(*this, "tutorial.back") && tray_only(), "guideBackHidesPanel")) return false;
    show_from_shell(true);
    if (!expect(tray_only(), "guideReactivateWithoutPanel")) return false;
    SendMessageW(hwnd_, kMsgTray, 0, NIN_KEYSELECT);
    if (!expect(IsWindowVisible(hwnd_) && ui_.anchored && ui_.tutorial_step == guide_step("panel") &&
                tutorial_->host_interactive(), "guideKeyboardFromTray")) return false;
    const auto* signal_ring = scene_.find("tutorial.target");
    if (!expect(signal_ring && scene_.visible_rect(*signal_ring).top >= scene_.viewport(*signal_ring).top + 1 &&
                scene_.visible_rect(*signal_ring).bottom <= scene_.viewport(*signal_ring).bottom - 1,
                "guideSignalOutlineVisible")) return false;
    navigate_compact("records");
    if (!expect(ui_.page == Page::records && ui_.tutorial_step == guide_step("history"), "guideHistory")) return false;
    navigate_compact("network");
    if (!expect(ui_.advanced_network && ui_.tutorial_step == guide_step("network"), "guideDetails")) return false;
    navigate_compact("settings");
    if (!expect(current_tutorial() == settings && settings->ui_.tutorial_step == guide_step("account") &&
                settings->tutorial_ && settings->tutorial_->host_interactive() && !tutorial_->host_interactive() &&
                settings->scene_.find("account.account") && !settings->scene_.find("tutorial.next"), "guideSingleEditor")) return false;
    for (int tab : {1, 2, 0}) {
        if (!expect(invoke(*settings, "settings.tab." + std::to_string(tab)) &&
                    settings->ui_.settings_tab == tab && settings->ui_.tutorial_step == first_settings_guide_step(tab) &&
                    settings->tutorial_->host_interactive() && settings->scene_.find("tutorial.target"),
                    "guideFollowsSettingsTab")) return false;
    }
    {
        const auto original = app_->settings().appearance;
        const bool preview = smoke_option(L"SZUCONNECT_SMOKE_FIELDS");
        wchar_t original_title[128]{};
        GetWindowTextW(settings->hwnd_, original_title, 128);
        const auto expose = [](HWND window, LONG_PTR flags) {
            SetWindowLongPtrW(window, GWL_EXSTYLE, flags);
            SetWindowPos(window, nullptr, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE |
                         SWP_NOSIZE | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        };
        const auto settings_flags = GetWindowLongPtrW(settings->hwnd_, GWL_EXSTYLE);
        const auto note_window = settings->tutorial_->host_window();
        const auto note_flags = GetWindowLongPtrW(note_window, GWL_EXSTYLE);
        for (const auto mode : {Appearance::dark, Appearance::light}) {
            app_->set_appearance(mode);
            settings->apply_theme();
            settings->transparency_allowed_ = true;
            settings->rebuild();
            auto& callout = *settings->tutorial_;
            const auto link = callout.leader_;
            constexpr auto passive = WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_LAYERED;
            if (!expect(link && IsWindowVisible(link) && (GetWindowLongPtrW(link, GWL_EXSTYLE) & passive) == passive &&
                        callout.host_scene().guide_note && (!callout.palette_.high_contrast || !callout.canvas_.has_backdrop()),
                        "guidePassiveLeader")) return false;
            for (const auto* id : {"account.account", "account.password"}) {
                settings->set_focus(id, true);
                const auto box = edit(*settings, id);
                if (!expect(box && GetFocus() == box, "tutorialFocus", true)) return false;
                const auto field_palette = [&](bool active) {
                    HDC dc = CreateCompatibleDC(nullptr);
                    if (!dc) return false;
                    const auto brush = SendMessageW(settings->hwnd_, WM_CTLCOLOREDIT,
                        reinterpret_cast<WPARAM>(dc), reinterpret_cast<LPARAM>(box));
                    const auto background = GetBkColor(dc), ink = GetTextColor(dc);
                    DeleteDC(dc);
                    const auto& palette = settings->palette_;
                    const auto fill = active ? palette.glass_field_focus : palette.glass_field;
                    return brush && ink == to_colorref(palette.text_primary) && ink != background &&
                        (!settings->canvas_.has_backdrop() || palette.high_contrast ||
                         background == RGB(fill >> 24, fill >> 16, fill >> 8));
                };
                const auto tap_edge = [&](bool right) {
                    const auto* field = settings->scene_.find(id);
                    if (!field) return false;
                    const auto r = settings->scene_.visible_rect(*field);
                    const auto scale = settings->host_scale();
                    const auto point = MAKELPARAM(static_cast<SHORT>((right ? r.right - 4 : r.left + 4) * scale),
                                                 static_cast<SHORT>((r.top + r.bottom) * .5f * scale));
                    SendMessageW(settings->hwnd_, WM_LBUTTONDOWN, MK_LBUTTON, point);
                    SendMessageW(settings->hwnd_, WM_LBUTTONUP, 0, point);
                    const auto selected = SendMessageW(box, EM_GETSEL, 0, 0);
                    const int index = right ? GetWindowTextLengthW(box) : 0;
                    return GetFocus() == box && LOWORD(selected) == index && HIWORD(selected) == index;
                };
                SetFocus(settings->hwnd_);
                if (!expect(field_palette(false) && tap_edge(false) && field_palette(true),
                            "guideEditPaddingAndInk", true)) return false;
                BYTE alpha{};
                DWORD flags{};
                RECT note{}, field_rect{}, overlap{};
                if (!expect(GetWindowRect(box, &field_rect) && GetWindowRect(settings->tutorial_->host_window(), &note) &&
                    !IntersectRect(&overlap, &note, &field_rect) && (settings->native_edit_fallback_ ||
                    (GetLayeredWindowAttributes(box, nullptr, &alpha, &flags) && alpha == 255 && (flags & LWA_ALPHA))),
                    "tutorialVisibleField", true)) return false;
                SendMessageW(box, EM_SETSEL, 0, -1);
                const bool masked_field = id == std::string_view("account.password");
                const auto typed = masked_field ? L"fixture-only" : L"TEST-123456";
                for (auto text = typed; *text; ++text) SendMessageW(box, WM_CHAR, *text, 1);
                RedrawWindow(settings->hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
                if (!expect(GetWindowTextLengthW(box) == int(std::wcslen(typed)) &&
                    bool(SendMessageW(box, EM_GETPASSWORDCHAR, 0, 0)) == masked_field, "guideMaskedInput", true)) return false;
                if (!expect(tap_edge(false) && tap_edge(true) &&
                    bool(SendMessageW(box, EM_GETPASSWORDCHAR, 0, 0)) == masked_field, "guideEditEdgeCaret", true)) return false;
            }
            if (preview) {
                expose(settings->hwnd_, (settings_flags & ~LONG_PTR(WS_EX_TOOLWINDOW)) | WS_EX_APPWINDOW);
                expose(note_window, (note_flags & ~LONG_PTR(WS_EX_TOOLWINDOW)) | WS_EX_APPWINDOW);
                SetWindowTextW(note_window, L"SZU Guide Test");
                SetWindowTextW(settings->hwnd_, settings->palette_.dark ? L"SZU Field Test Dark" : L"SZU Field Test Light");
                std::printf("field preview dark=%d material=%d note=%d h=%.2f\n", int(settings->palette_.dark),
                            int(settings->canvas_.has_backdrop()), int(callout.canvas_.has_backdrop()), settings->height_dip());
                std::fflush(stdout);
                const auto until = motion_clock() + 7.;
                while (motion_clock() < until) if (!pump_animation()) return false;
                SetWindowTextW(settings->hwnd_, original_title);
                SetWindowTextW(note_window, T("guide.welcome.title").c_str());
                expose(note_window, note_flags);
                expose(settings->hwnd_, settings_flags);
            }
            if (!expect(hit_note(*settings, "tutorial.back") && current_tutorial() == this && ui_.anchored &&
                        IsWindowVisible(hwnd_) && app_->snapshot().draft_complete &&
                        hit_note(*this, "tutorial.next") && current_tutorial() == settings && app_->snapshot().draft_complete,
                        "guideDraftSurvivesBack", true)) return false;
            app_->discard_draft();
            settings->ui_.reload_account_inputs = true;
            settings->rebuild();
        }
        app_->set_appearance(original);
        settings->apply_theme();
        settings->rebuild();
    }
    const auto ended_at_tray = [&] {
        refresh_windows();
        return !current_tutorial() && !IsWindowVisible(hwnd_) && !popup_.ready() &&
               !IsWindowVisible(settings->hwnd_) && !settings->tutorial_->host_interactive() &&
               !IsWindowVisible(settings->tutorial_->leader_) && !tutorial_->host_interactive();
    };
    if (!expect(settings->on_key(VK_ESCAPE) && ended_at_tray(), "guideEscStaysAtTray")) return false;
    if (!expect(tool("settings", "settings") == settings && invoke(*settings, "settings.tab.2") &&
                settings->ui_.settings_tab == 2, "guideOpenGeneral")) return false;
    settings->set_focus("settings.help", true);
    settings->move_focus(-1);
    const auto* replay = settings->scene_.find("settings.tutorial");
    if (!expect(replay && settings->interaction_.focused == replay->id && GetFocus() == settings->hwnd_ &&
                settings->scene_.visible_rect(*replay).top >= settings->scene_.viewport(*replay).top &&
                settings->scene_.visible_rect(*replay).bottom <= settings->scene_.viewport(*replay).bottom,
                "guideReplayFocusBeforeHelp")) return false;
    if (!expect(invoke(*settings, "settings.tutorial") && !IsWindowVisible(settings->hwnd_) &&
                current_tutorial() == this && tray_only(), "guideReplayFromGeneral")) return false;
    refresh_windows();
    if (!expect(tray_only() && !host_interactive(), "guideRefreshKeepsPanelHidden")) return false;
    for (int step = 1; step <= int(kGuideSteps.size()); ++step) {
        auto* active_guide = current_tutorial();
        if (step == guide_step("finish")) {
            const auto* ring = settings->scene_.find("tutorial.target");
            const auto* entry = settings->scene_.find("settings.tutorial");
            if (!expect(active_guide == settings && ring && entry && ring->rect.top < entry->rect.top &&
                        ring->rect.bottom > entry->rect.bottom &&
                        settings->scene_.visible_rect(*ring).top >= settings->scene_.viewport(*ring).top &&
                        settings->scene_.visible_rect(*ring).bottom <= settings->scene_.viewport(*ring).bottom,
                        "guideReplayOutlined")) return false;
        }
        if (!expect(active_guide && active_guide == (tutorial_settings_tab(step) < 0 ? this : settings) &&
                    active_guide->ui_.tutorial_step == step &&
                    (step == 1 ? tray_only() : (active_guide->scene_.find("tutorial.target") && IsWindowVisible(active_guide->hwnd_))) &&
                    (step != guide_step("panel") || ui_.anchored) &&
                    !active_guide->scene_.find("tutorial.next") && active_guide->tutorial_ &&
                    active_guide->tutorial_->host_interactive() && hit_note(*active_guide, "tutorial.next"),
                    "guideLiveStep")) return false;
    }
    if (!expect(!current_tutorial() && !app_->should_start_tutorial() && app_->settings().tutorial == "completed" &&
                ui_.anchored && IsWindowVisible(hwnd_) && !IsWindowVisible(settings->hwnd_), "guideCompleteAtTray")) return false;

    const auto replay_settings = [&](int step) {
        if (tool("settings", "settings") != settings) return false;
        if (settings->ui_.settings_tab != 2 && !invoke(*settings, "settings.tab.2")) return false;
        if (!invoke(*settings, "settings.tutorial") || !tray_only()) return false;
        SendMessageW(hwnd_, kMsgTray, 0, NIN_SELECT);
        if (!ui_.anchored || !IsWindowVisible(hwnd_)) return false;
        show_tutorial_step(step);
        return current_tutorial() == settings && !IsWindowVisible(hwnd_) && settings->tutorial_->host_interactive();
    };
    if (!expect(replay_settings(guide_step("probe")), "guideReplayDetection")) return false;
    SendMessageW(settings->hwnd_, WM_CLOSE, 0, 0);
    if (!expect(ended_at_tray(), "guideWindowCloseStaysAtTray") ||
        !expect(replay_settings(guide_step("finish")), "guideReplayLastStep") ||
        !expect(hit_note(*settings, "tutorial.close") && ended_at_tray() &&
                app_->settings().tutorial == "completed", "guideReplayDismissStaysAtTray") ||
        !expect(replay_settings(guide_step("account")), "guideReplayAccount")) return false;
    SendMessageW(settings->tutorial_->host_window(), WM_KEYDOWN, VK_ESCAPE, 0);
    if (!expect(ended_at_tray(), "guideNoteEscapeStaysAtTray")) return false;
    SendMessageW(hwnd_, kMsgTray, 0, NIN_KEYSELECT);
    if (!expect(IsWindowVisible(hwnd_) && ui_.anchored && !current_tutorial(), "guideExitAllowsNextTrayOpen")) return false;
    hide_to_tray();
    show_and_focus();
    ui_.begin_network_edit("fixture", false, L"");
    open_overlay("memoryRename");
    auto name = edit(*this, "memory.name");
    const auto cue_matches = [](HWND control, const char* key) {
        wchar_t cue[256]{};
        return control && SendMessageW(control, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(cue), 256) && T(key) == cue;
    };
    if (!expect(name && cue_matches(name, "memory.namePlaceholder") &&
                edit_labels_.at("memory.name") == T("memory.renameTitle"), "renameCue", true) ||
        !expect(SetWindowTextW(name, L"offline-title") && on_key(VK_ESCAPE) && ui_.network_edit_pending() &&
                ui_.network_name_draft == L"offline-title", "escapeProtectsNameDraft", true) ||
        !expect(invoke(*this, "memory.nameCancel") && !GetWindowTextLengthW(name) && !ui_.network_edit_pending() &&
                ui_.network_name_draft.empty(), "releaseRenameField", true)) return false;
    ui_.begin_network_edit("fixture", true, L"");
    open_overlay("wifiName");
    if (!expect(edit(*this, "memory.name") == name && cue_matches(name, "wifiRecovery.windows.manualSSID.placeholder") &&
                edit_labels_.at("memory.name") == T("wifiRecovery.windows.manualSSID"), "wifiCue", true) ||
        !expect(!GetWindowTextLengthW(name) && on_key(VK_ESCAPE) && ui_.overlays.empty(), "wifiDismiss", true)) return false;
    auto* help = tool("help", "help");
    if (!expect(help != nullptr, "openHelp")) return false;
    auto help_search = edit(*help, "help.search");
    if (!expect(help_search && SetWindowTextW(help_search, L"Wi-Fi") && help->ui_.help_search == L"Wi-Fi", "helpSearchEdit", true) ||
        !expect(help->on_key(VK_ESCAPE) && help->ui_.help_search.empty() && IsWindowVisible(help->hwnd_), "clearHelpSearch") ||
        !expect(!GetWindowTextLengthW(help_search), "helpFieldCleared", true) ||
        !expect(help->on_key(VK_ESCAPE) && !IsWindowVisible(help->hwnd_), "closeHelp")) return false;
    auto* about = tool("about", "about");
    if (!expect(about && about->scene_.find("about.version"), "openAbout") ||
        !expect(invoke(*about, "about.licenses.disclosure") && about->ui_.licenses_expanded, "openLicenses") ||
        !expect(invoke(*about, "about.licenses.disclosure") && !about->ui_.licenses_expanded, "closeLicenses") ||
        !expect(about->on_key(VK_ESCAPE) && !IsWindowVisible(about->hwnd_), "closeAbout")) return false;
    wchar_t tools_flag[2]{};
    if (offline_smoke_ && app_->offline_smoke() && exercise_animation() &&
        GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_TOOL_FILM", tools_flag, 2) == 1 && tools_flag[0] == L'1') {
        const auto hold = [](double seconds) {
            const auto end = motion_clock() + seconds;
            while (motion_clock() < end) if (!pump_animation()) return false;
            return true;
        };
        const auto report = [](const char* tool_name, HWND handle, int frames, double elapsed) {
            RECT box{};
            GetWindowRect(handle, &box);
            std::printf("surface=%s left=%ld top=%ld w=%ld h=%ld frames=%d ms=%.1f\n", tool_name,
                box.left, box.top, box.right - box.left, box.bottom - box.top, frames, elapsed * 1000);
            std::fflush(stdout);
        };
        bool repeat = false;
        for (const auto* tool_name : {"settings", "help", "about", "proxyAssistant", "settings"}) {
            auto& window = *tools_.at(tool_name);
            if (!expect(!IsWindowVisible(window.hwnd_), "hiddenBeforeToolReveal")) return false;
            window.exercise_controls_ = true;
            const auto previous_palette = window.palette_;
            const bool dark = &window == settings && repeat;
            if (dark) {
                window.palette_ = make_palette(true, false);
                apply_window_frame(window.hwnd_, window.palette_);
            }
            window.transparency_allowed_ = true;
            window.update_popup_backdrop();
            window.keyboard_cues_ = false;
            if (&window == settings) window.ui_.settings_tab = 0;
            SetWindowPos(window.hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
            if (!hold(.13)) return false;
            report("begin", window.hwnd_, 0, 0.);
            open_tool(tool_name, tool_name);
            auto& entrance = window.compact_window_;
            const auto start = motion_clock();
            auto alpha = entrance.alpha();
            const bool animated = entrance.revealing_tool();
            RECT tool_bounds{};
            GetWindowRect(window.hwnd_, &tool_bounds);
            if (!expect(window.host_interactive() && (animated ? alpha == 0.f && entrance.tool_scale() == .97f :
                        window.reduce_motion_ || window.palette_.high_contrast || visuals_paused() || limit_motion()), "toolRevealOrigin")) return false;
            int frames = 0;
            while (entrance.revealing_tool() || window.edits_waiting_) {
                if (!pump_animation() || motion_clock() - start > 2.) return expect(false, "toolRevealStalled");
                RECT current{};
                if (!GetWindowRect(window.hwnd_, &current) || !EqualRect(&current, &tool_bounds) ||
                    entrance.alpha() < alpha || entrance.alpha() > 1.f) return expect(false, "toolRevealContinuity");
                if (entrance.alpha() != alpha) ++frames;
                alpha = entrance.alpha();
            }
            report(dark ? "settingsDark" : tool_name, window.hwnd_, frames, motion_clock() - start);
            if (!expect((!animated || frames > 1) && entrance.tool_scale() == 1.f && alpha == 1.f &&
                        (&window != help || edit(window, "help.search")), "toolRevealFinal")) return false;
            if (!hold(.20)) return false;
            if (&window == settings) {
                if (!expect(invoke(window, "settings.guard.disclosure"), "toolGuardOpen") || !hold(.32)) return false;
                window.set_focus("guard.memory.info", true);
                if (!expect(invoke(window, "guard.memory.info") && window.info_ && window.info_->visible(), "toolInfoOpen")) return false;
                report("info", window.info_->host_window(), 0, 0.);
                if (!hold(.43) || !expect(window.on_key(VK_ESCAPE) && !window.info_->visible() &&
                    window.host_interactive() && window.on_key(VK_ESCAPE), "toolInfoEsc")) return false;
            }
            GetWindowRect(window.hwnd_, &tool_bounds);
            const auto serial = window.presentation_;
            const auto out = motion_clock();
            if (&window == help) SendMessageW(window.hwnd_, WM_KEYDOWN, VK_ESCAPE, 1);
            else if (&window == settings || &window == about) {
                MSG close{};
                if (!expect(invoke(window, &window == settings ? "settings.close" : "about.close") &&
                    PeekMessageW(&close, window.hwnd_, kClosePresentation, kClosePresentation, PM_REMOVE),
                    "captionRequestsToolExit")) return false;
                DispatchMessageW(&close);
            } else SendMessageW(window.hwnd_, WM_CLOSE, 0, 0);
            if (!expect(!window.host_interactive() && window.presentation_ != serial &&
                        (!animated || (window.hiding_ && entrance.exiting_tool())), "toolExitRevokesInput")) return false;
            SendMessageW(window.hwnd_, kClosePresentation, serial, 0);
            SendMessageW(window.hwnd_, WM_KEYDOWN, VK_RETURN, 1);
            window.request_rebuild();
            frames = 0;
            const auto before_close = window.smoke_result_.render_frames;
            while (IsWindowVisible(window.hwnd_)) {
                if (!pump_animation() || motion_clock() - out > 1.) return expect(false, "toolExitStalled");
                if (!IsWindowVisible(window.hwnd_)) break;
                RECT current{};
                if (!GetWindowRect(window.hwnd_, &current) || !EqualRect(&current, &tool_bounds) ||
                    window.host_interactive() || entrance.alpha() > alpha || !entrance.exiting_tool() ||
                    std::any_of(window.edits_.begin(), window.edits_.end(), [](const auto& e) { return IsWindowVisible(e.second); }))
                    return expect(false, "toolExitContinuity");
                if (entrance.alpha() < alpha) ++frames;
                alpha = entrance.alpha();
            }
            const int painted = window.smoke_result_.render_frames - before_close;
            report("exit", window.hwnd_, painted, motion_clock() - out);
            if (!expect(!window.hiding_ && !entrance.tracking(CompactWindow::Track::window) &&
                        !entrance.tracking(CompactWindow::Track::controls) && !entrance.tracking(CompactWindow::Track::signal) &&
                        (!animated || (frames > 1 && painted > 1 && alpha < .85f && motion_clock() - out < .34)),
                        "toolExitPainted")) return false;
            if (&window == settings) repeat = true;
            if (dark) {
                window.palette_ = previous_palette;
                apply_window_frame(window.hwnd_, window.palette_);
            }
            SetWindowPos(window.hwnd_, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
            window.exercise_controls_ = false;
            window.refresh_transparency();
            window.update_popup_backdrop();
            if (!expect(!entrance.animating() && !IsWindowVisible(window.hwnd_), "toolRevealHidden")) return false;
        }
        help->exercise_controls_ = true;
        open_tool("help", "help");
        auto& help_motion = help->compact_window_;
        if (help_motion.revealing_tool()) {
            if (!hold(.09)) return false;
            const float partial = help_motion.alpha();
            SendMessageW(help->hwnd_, WM_KEYDOWN, VK_ESCAPE, 1);
            if (!expect(partial > 0 && partial < 1 && help_motion.exiting_tool() && help_motion.alpha() == partial,
                        "toolReverseDuringOpen") || !hold(.035)) return false;
            const float returning = help_motion.alpha();
            open_tool("help", "help");
            if (!expect(returning < partial && returning > 0 && help_motion.alpha() == returning &&
                        help->host_interactive() && !help_motion.exiting_tool(), "toolReverseDuringClose") ||
                !hold(.39) || !expect(help->host_interactive() && !help_motion.animating(), "toolOldCloseExpired")) return false;
            const auto reduced = std::exchange(help->reduce_motion_, true);
            SendMessageW(help->hwnd_, WM_CLOSE, 0, 0);
            if (!expect(!IsWindowVisible(help->hwnd_) && !help_motion.animating(), "toolExitReduced")) return false;
            help->reduce_motion_ = reduced;
            open_tool("help", "help");
        }
        help->set_focus("help.search", true);
        if (!expect(!help->compact_window_.revealing_tool() && edit(*help, "help.search") &&
                    GetFocus() == edit(*help, "help.search"), "revealInterruptedByEdit")) return false;
        help->close_tool();
        help->exercise_controls_ = false;
        std::puts("surface=done");
        std::fflush(stdout);
    }
    if (!expect(app_->fake_auth_passed() && app_->runtime_evidence().fake_auth_submissions == 1, "unexpectedSubmission") ||
        !expect(smoke_result_.native_painted_pages.size() == 5, "nativeCompactPages")) return false;
    return true;
}

bool MainWindow::check_tray_popup() {
    if (!offline_smoke_ || !app_ || !app_->offline_smoke() || owner_) return false;
    auto check = [this](bool result, const char* reason) {
        if (!result) smoke_result_.failure = reason;
        else ++smoke_result_.interaction_checks;
        return result;
    };
    hide_to_tray();
    popup_test_time_ = motion_clock();
    exercise_popup_ = true;
    refresh_transparency();
    const auto verify_tray_frame = [&](bool pinned) {
        const bool topmost = (GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (!check(topmost == pinned, pinned ? "trayPinned" : "trayNormalBand")) return false;
        COLORREF border{};
        if (FAILED(DwmGetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &border, sizeof border))) return true;
        return check((border == DWMWA_COLOR_NONE) == (pinned && !palette_.high_contrast),
                     pinned ? "trayAttachedBorder" : "trayDefaultBorder");
    };
    const auto verify_material = [&](int type) {
        int actual = 0;
        const bool supported = SUCCEEDED(DwmGetWindowAttribute(hwnd_, 38, &actual, sizeof actual));
        if (!check((GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_CAPTION) == 0, "customFrameOnly")) return false;
        const int expected_material = untinted_blur_ ? 1 : type;
        if (!check(!canvas_.has_backdrop() || !supported || actual == expected_material, "nativeMaterial")) return false;
        if (!check(((GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME) != 0) == !ui_.anchored,
                   "resizeBorderOnlyWhenDetached")) return false;
        return verify_tray_frame(ui_.anchored) && check(!ui_.anchored || !scene_.find("compact.close"), "attachedNoCaption");
    };
    const auto advance = [this](double delta) { advance_popup(popup_test_time_ += delta); };
    const int initial_probes = app_->runtime_evidence().fake_probe_calls;
    const int initial_wifi = app_->runtime_evidence().fake_wifi_calls;
    const int accepted = app_->runtime_evidence().fake_auth_submissions;
    const auto open = [&] { SendMessageW(hwnd_, kMsgTray, 0, NIN_KEYSELECT); };
    auto expected = [this](bool visible, bool animating) {
        return (IsWindowVisible(hwnd_) != FALSE) == visible && ui_.anchored == visible &&
            tray_transition_.opening() == visible && tray_transition_.live() == animating &&
            popup_.ready() == animating &&
            !(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_LAYERED) && popup_.covered() ==
                (animating && visible && !popup_.handed_off());
    };
    const auto covered_close = [&](bool reverse, double elapsed, bool outside = false) {
        HWND cover = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, L"STATIC", L"", WS_POPUP,
            0, 0, 1, 1, nullptr, nullptr, instance_, nullptr);
        if (!check(cover != nullptr, "trayCoverCreate")) return false;
        const auto run = [&] {
            if (!check(TrayPopup::place_cover_for_smoke(hwnd_, cover, reverse ? &popup_ : nullptr),
                       reverse ? "trayReverseCoverSetup" : "trayCoverSetup")) return false;
            const auto ordered = [&](const char* step) {
                if (const auto error = popup_.cover_error_for_smoke(cover)) {
                    std::fprintf(stderr, "%s: %s\n", step, error);
                    return check(false, error);
                }
                return check(true, step);
            };
            if (outside) {
                SendMessageW(hwnd_, WM_ACTIVATEAPP, FALSE, 0);
                SendMessageW(hwnd_, WM_ACTIVATE, WA_INACTIVE, 0);
                const auto due = dismiss_after_;
                if (!check(due && dismiss_presentation_ == presentation_, "trayBlurArmed")) return false;
                dismiss_if_outside(due - 1, false, nullptr);
                dismiss_if_outside(due, true, nullptr);
                if (!check(expected(true, false) && dismiss_after_ == due, "trayWaitsForRelease")) return false;
                dismiss_if_outside(due + 1, false, nullptr);
                if (!check(!dismiss_after_ && expected(false, true), "trayOutsideStartsClose")) return false;
            } else open();
            if (!verify_tray_frame(false) || !ordered(reverse ? "trayReverseFirst" : "trayClosingFirst")) return false;
            if (outside) {
                constexpr int frames = 20;
                for (int i = 0; i < frames; ++i) {
                    advance(elapsed / frames);
                    if (!ordered("trayOutsideFrame") || !check(expected(false, true), "trayOutsideRetainsLayer")) return false;
                }
                return true;
            }
            advance(elapsed);
            return ordered(reverse ? "trayReverseMoving" : "trayClosingMoving");
        };
        const bool ok = run();
        DestroyWindow(cover);
        return ok;
    };
    wchar_t requested[2]{};
    if (GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_TRAY", requested, 2) == 1 && requested[0] == L'1') {
        auto& trace = smoke_result_.tray_trace;
        trace.requested = true;
        TrayShowObserver observer{hwnd_, trace};
        if (!check(observer.install(), "trayObserver")) return false;
        const double start = popup_test_time_;
        std::size_t budget = kSmokeBitmapBudgetBytes;
        const auto tick = [&](double seconds) {
            popup_test_time_ += seconds;
            SendMessageW(hwnd_, WM_TIMER, TrayPopup::timer, 0);
        };
        const auto sample = [&](const char* step, bool visible, bool running) {
            auto& s = trace.samples.emplace_back();
            s.step = step;
            s.elapsed_ms = std::round((popup_test_time_ - start) * 1000);
            s.expansion = tray_transition_.progress().expand;
            s.layer_alpha = popup_.layer_alpha();
            s.opening = tray_transition_.opening();
            s.running = tray_transition_.live();
            return check(sample_host_mask(hwnd_, s) && expected(visible, running) &&
                         (!running || sample_submitted_layer(hwnd_, popup_, s.layer, budget)), step);
        };
        const auto hidden_start = [&](const char* step, auto present) {
            const auto before = trace.shows + trace.positions;
            const auto clears = smoke_clear_before_cover_;
            observer.guarded = true;
            present();
            observer.guarded = false;
            return sample(step, true, true) && check(smoke_clear_before_cover_ == clears + 1, "trayHiddenClear") &&
                check(trace.masked_before_show &&
                before < trace.shows + trace.positions && tray_transition_.progress().expand == 0, "trayStartMask");
        };
        const auto activate_again = [&] { SendMessageW(hwnd_, win::SingleInstance::activation_message(), 0, 0); };
        const auto passive = [&] {
            const auto before = tray_transition_.progress();
            SendMessageW(hwnd_, WM_GETOBJECT, 0, static_cast<LPARAM>(UiaRootObjectId));
            Microsoft::WRL::ComPtr<IRawElementProviderFragment> node;
            Microsoft::WRL::ComPtr<IRawElementProviderSimple> provider;
            if (access_) node.Attach(access_->retained_node_for_smoke("compact.more"));
            VARIANT value{};
            const bool read = node && SUCCEEDED(node.As(&provider)) && provider &&
                SUCCEEDED(provider->GetPropertyValue(UIA_NamePropertyId, &value)) && value.vt == VT_BSTR;
            VariantClear(&value);
            return check(read && expected(true, true) && tray_transition_.progress() == before, "trayUiaRead");
        };
        update_tray(true);
        if (!check(tray_.prepare_smoke_mark(*app_, GetSystemMetricsForDpi(SM_CXSMICON, static_cast<UINT>(dpi_))),
                   "trayOfflineGlyph")) return false;
        const auto mark = tray_.mark();
        if (!check(tray_.has_mark() && mark.kind == design::Mark::ok && mark.solid() && mark.flat(),
                   "trayConnectedGlyph")) return false;
        if (!hidden_start("trayFirst", [&] { SendMessageW(hwnd_, kMsgTray, 0, NIN_SELECT); }) ||
            !check(trace.samples.front().layer.ink != 0, "trayFirstPixels") ||
            !check(!popup_.motion_glass_visible(), "trayGlyphWithoutGlass") || !passive()) return false;
        {
            const auto& flight = smoke_open_.layer;
            const auto reused = flight.reused;
            tick(.004);
            tick(.005);
            SmokeFrame early;
            auto temporary = trace.samples.front().layer.bmp.size();
            if (!check(expected(true, true) && flight.reused == reused + 2 && !flight.glyph_release &&
                       sample_submitted_layer(hwnd_, popup_, early, temporary) &&
                       early.bmp == trace.samples.front().layer.bmp, "trayReusesSubmittedGlyph")) return false;
            tick(.003);
            if (!check(expected(true, true) && flight.reused == reused + 2 && flight.glyph_release &&
                       !popup_.motion_glass_visible(), "trayReleasesGlyphOnce")) return false;
        }
        tick(.118);
        if (!sample("trayMiddle", true, true) || !passive()) return false;
        tick(.17);
        if (!sample("trayBeforeHandoff", true, true)) return false;
        if (!check(!canvas_.has_backdrop() || popup_.motion_glass_visible(), "trayMovingMaterial")) return false;
        const auto grows = [](const SmokeTraySample& a, const SmokeTraySample& b) {
            return a.clip_width < b.clip_width && a.clip_height < b.clip_height &&
                   a.expansion < b.expansion && a.layer.ink < b.layer.ink;
        };
        if (!check(grows(trace.samples[0], trace.samples[1]) && grows(trace.samples[1], trace.samples[2]),
                   "trayNativeGrowth")) return false;
        bool inspected = false, single_tint = false;
        observer.after_paint = [&] {
            if (inspected || !popup_.handed_off()) return;
            inspected = true;
            UINT w = 0, h = 0;
            std::vector<std::uint8_t> pixels;
            if (!popup_.read_smoke_frame(hwnd_, w, h, pixels) || !w || !h || popup_.layer_alpha() != 255) return;
            const auto center = (std::size_t(h / 2) * w + w / 2) * 4;
            single_tint = center + 3 < pixels.size() && pixels[center + 3] == 0;
        };
        BYTE last_alpha = 255;
        int fading_frames = 0;
        const auto sample_handoff = [&] {
            trace.handoff.push_back({std::round((popup_test_time_ - start) * 1000), popup_.layer_alpha(),
                                     popup_.covered()});
        };
        for (int i = 1; i <= 17; ++i) {
            tick(1. / 60);
            sample_handoff();
            const auto alpha = popup_.layer_alpha();
            if (!check(expected(true, true) && alpha <= last_alpha, "trayFadeOrder")) return false;
            if (alpha < 255) {
                if (!check(!popup_.motion_glass_visible(), "traySingleMaterial")) return false;
                if (!check(popup_.handed_off() && host_interactive() &&
                           tray_transition_.progress().expand > .99, "trayNativeUnderlay")) return false;
                if (alpha && alpha < last_alpha) ++fading_frames;
            }
            last_alpha = alpha;
        }
        observer.after_paint = {};
        if (!check(inspected && single_tint, "trayShadowOnlyAtNativePaint")) return false;
        if (!verify_material(3) || !check(fading_frames >= 2 && last_alpha < 32, "traySmoothHandoff") ||
            !sample("trayEnd", true, true) ||
            !check(!trace.samples.back().layered && !trace.samples.back().clip_width &&
                   !trace.samples.back().clip_height, "trayNativeUnmasked")) return false;
        tick(.006);
        sample_handoff();
        if (!check(popup_.layer_alpha() == 0 && popup_.handed_off(), "trayNoResidualLayer")) return false;
        tick(.02);
        if (!sample("traySettled", true, false) || !check(host_interactive(), "trayHostReady")) return false;
        if (!covered_close(false, .14) || !sample("trayClosing", false, true)) return false;
        tick(.3);
        if (!sample("trayHidden", false, false)) return false;
        if (!hidden_start("trayReopen", open)) return false;
        tick(.12);
        if (!sample("trayBeforeReverse", true, true)) return false;
        const auto outward = tray_transition_.progress();
        SendMessageW(hwnd_, WM_KEYDOWN, VK_ESCAPE, 0);
        if (!check(expected(false, true) && tray_transition_.progress() == outward, "trayNoClosingJump")) return false;
        tick(.017);
        if (!check(tray_transition_.progress().expand > outward.expand, "trayCarryOnReverse")) return false;
        tick(.066);
        const auto reverse_frame = trace.samples.size();
        if (!sample("trayReverse", false, true)) return false;
        const auto inward = tray_transition_.progress();
        const auto clears = smoke_clear_before_cover_;
        const auto shows = trace.shows + trace.positions;
        bool refreshed = false;
        observer.painted_seed = false;
        observer.drop_seed = true;
        observer.on_reverse_show = [&] {
            const auto layout = compact_window_.tray_layout(hwnd_);
            if (!layout || scene_.widgets.empty()) return;
            auto changed = scene_;
            changed.widgets.front().id += ".updated";
            refreshed = popup_.refresh(hwnd_, *layout, changed, palette_, taskbar_dark_, dpi_,
                canvas_.text_rendering_info().text_scale, spin_, tray_transition_.progress(), &canvas_);
        };
        observer.guarded = true;
        open();
        observer.guarded = false;
        if (!check(trace.masked_before_show && shows < trace.shows + trace.positions, "trayReverseStartMask") ||
            !check(smoke_clear_before_cover_ == clears + 1, "trayReversalClear") ||
            !check(refreshed && !observer.drop_seed && observer.painted_seed, "trayReverseVisibleClearOnRefresh")) return false;
        if (!sample("trayTurnBack", true, true) || !check(inward.expand < outward.expand &&
            tray_transition_.progress() == inward, "trayNoReopenJump") ||
            !check(trace.samples.back().clip_width > trace.samples.front().clip_width &&
                   trace.samples.back().clip_height > trace.samples.front().clip_height, "trayReverseHitBounds") ||
            !check(trace.samples[reverse_frame].layer.bmp == trace.samples.back().layer.bmp,
                   "traySameReversePixels")) return false;
        tick(.12);
        if (!check(tray_transition_.progress().expand > inward.expand, "trayReopenContinues")) return false;
        tick(.6);
        if (!sample("trayReopened", true, false)) return false;
        open();
        tick(.42);
        if (!hidden_start("traySecondInstance", activate_again)) return false;
        tick(.09);
        const auto current = tray_transition_.progress();
        const auto active = presentation_;
        activate_again();
        if (!sample("trayActivationAgain", true, true) || !check(current.expand > 0 && current == tray_transition_.progress() &&
            active == presentation_, "trayActivationNoRestart") || !passive()) return false;
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> focus;
        focus.Attach(access_->retained_node_for_smoke("compact.more"));
        if (!check(focus && SUCCEEDED(focus->SetFocus()), "trayUiaFocus") || !sample("trayFocused", true, false)) return false;
        open();
        tick(.42);
        if (!hidden_start("trayOpenCommand", [&] { show_from_shell(true, 0, NIN_KEYSELECT); })) return false;
        tick(.1);
        Microsoft::WRL::ComPtr<IRawElementProviderFragment> button;
        Microsoft::WRL::ComPtr<IInvokeProvider> invoke;
        button.Attach(access_->retained_node_for_smoke("compact.more"));
        if (!check(button && SUCCEEDED(button.As(&invoke)) && invoke && SUCCEEDED(invoke->Invoke()) &&
                   !pending_activations_.empty(), "trayUiaInvoke") || !sample("trayInvoked", true, false)) return false;
        const auto invoked_presentation = presentation_;
        open();
        tick(.42);
        if (!sample("trayClosed", false, false) || !check(pending_activations_.empty(), "trayCancelledActivation")) return false;
        if (!hidden_start("trayConfiguredLaunch", [&] { show(); })) return false;
        tick(.02);
        const auto old_pose = tray_transition_.progress();
        SendMessageW(hwnd_, kMsgActivateWidget, invoked_presentation, 0);
        if (!check(invoked_presentation != presentation_ && expected(true, true) &&
                   tray_transition_.progress() == old_pose && pending_activations_.empty(), "trayStaleUia") ||
            !check(previous_revision_.has_value(), "trayHasReportRevision")) return false;
        const auto old_generation = content_generation_;
        ++previous_revision_->report;
        rebuild();
        if (!sample("trayReportChanged", true, true) || !check(content_generation_ != old_generation &&
            tray_transition_.progress() == old_pose, "trayContinueAfterReport")) return false;
        tick(.08);
        if (!check(tray_transition_.progress().expand > old_pose.expand, "trayNextReportFrame")) return false;
        tick(.61);
        if (!sample("trayLaunchSettled", true, false)) return false;
        ShowWindow(hwnd_, SW_MINIMIZE);
        if (!check(IsIconic(hwnd_) && ui_.anchored && restore_attached_ && !popup_.ready(), "trayMinimize")) return false;
        open();
        if (!sample("trayRestoreAttached", true, true) || !check(!IsIconic(hwnd_) && !restore_attached_,
                                                              "trayRestored")) return false;
        tick(.61);
        if (!sample("trayRestoredSettled", true, false)) return false;
        open();
        tick(.42);
        open();
        tick(.028);
        if (!check(expected(true, true) && popup_.needs_content() && tray_transition_.progress().expand < .045,
                   "trayGlyphBeforeText")) return false;
        open();
        tick(.016);
        if (!check(expected(false, true) && popup_.needs_content() && tray_transition_.progress().expand > .045,
                   "trayNoHiddenTextOnCarry")) return false;
        open();
        tick(.14);
        if (!check(expected(true, true) && !popup_.needs_content(), "trayTextAfterSecondTurn")) return false;
        tick(.61);
        open();
        tick(.42);
        app_->set_draft("fixture-draft", "placeholder");
        show();
        if (!check(app_->snapshot().unsaved_changes && host_interactive() && !ui_.anchored &&
                   !popup_.ready(), "trayDraftDetached")) return false;
        app_->discard_draft();
        activate_again();
        open();
        if (!check(!app_->snapshot().unsaved_changes && host_interactive() && !ui_.anchored &&
                   !popup_.ready(), "trayKeepDetached")) return false;
        hide_to_tray();
        if (!sample("trayDetachedClosed", false, false) || !check(
            app_->runtime_evidence().fake_auth_submissions == accepted, "trayNoSideEffects")) return false;
        trace.completed = true;
    }
    open();
    if (!check(expected(true, true), "attachedMotionStart")) return false;
    const auto builds = smoke_scene_builds_;
    for (int i = 1; i <= 5; ++i) advance(.01);
    const auto pose = tray_transition_.progress().expand;
    if (!check(pose > 0 && pose < 1 && smoke_scene_builds_ == builds, "attachedFixedLayout")) return false;
    const auto old = presentation_;
    SendMessageW(hwnd_, WM_KEYDOWN, VK_ESCAPE, 0);
    if (!check(expected(false, true) && presentation_ != old && !host_interactive() &&
        !signal_timer_armed_ && !clock_timer_armed_ && !spin_timer_armed_, "attachedEscapeCloses")) return false;
    if (!check(tray_transition_.progress().expand >= pose, "attachedReverseContinuity")) return false;
    open();
    if (!check(expected(true, true) && presentation_ != old, "attachedReopen")) return false;
    if (!check(std::abs(tray_transition_.progress().expand - pose) < 1e-6, "attachedSameFrame")) return false;
    // A probe can complete while the native window is already hidden. Reopening
    // must use the new generation without replaying the flight from the icon.
    advance(1);
    open();
    advance(.08);
    const auto turning = tray_transition_.progress();
    if (!check(expected(false, true) && previous_revision_ && turning.expand > .4 && turning.expand < .9,
               "attachedHiddenReportFlight")) return false;
    const auto closing_generation = content_generation_;
    ++previous_revision_->report;
    open();
    if (!check(expected(true, true) && content_generation_ != closing_generation &&
               popup_generation_ == content_generation_ && tray_transition_.progress() == turning,
               "attachedHiddenReportReversal")) return false;
    advance(.01);
    if (!check(tray_transition_.progress().expand < turning.expand, "attachedHiddenReportMomentum")) return false;
    advance(1);
    if (!check(expected(true, false) && host_interactive() && !GetCapture(), "attachedReady") ||
        !verify_tray_frame(true)) return false;
    SendMessageW(hwnd_, WM_ACTIVATEAPP, FALSE, 0);
    if (!check(dismiss_presentation_ == presentation_ && dismiss_after_ && expected(true, false),
               "attachedDismissAfterUtilityBlur")) return false;
    SendMessageW(hwnd_, WM_ACTIVATEAPP, TRUE, 0);
    if (!check(!dismiss_presentation_ && !dismiss_after_ && expected(true, false),
               "attachedReturnBeforeDismiss")) return false;
    if (!covered_close(false, .36, true)) return false;
    advance(.06);
    if (!check(expected(false, false), "trayOutsideSleeps")) return false;
    open();
    advance(1);
    if (!check(expected(true, false) && host_interactive(), "trayOutsideReopen")) return false;
    const auto gen = presentation_;
    open();
    if (!check(expected(false, true) && gen != presentation_, "attachedToggleCloses")) return false;
    advance(1);
    if (!check(expected(false, false) && !host_interactive(), "attachedSleep")) return false;
    const auto hidden = smoke_scene_builds_;
    SendMessageW(hwnd_, WM_TIMER, TrayPopup::timer, 0);
    if (!check(hidden == smoke_scene_builds_ && !popup_.ready(), "attachedLateTimer")) return false;
    const auto original_transparency = std::exchange(transparency_allowed_, false);
    open();
    if (!check(expected(true, true), "attachedOpaqueMotion")) return false;
    advance(1);
    open();
    advance(1);
    transparency_allowed_ = original_transparency;
    for (auto* flag : {&palette_.high_contrast, &reduce_motion_}) {
        const bool enabled = *flag;
        *flag = !enabled;
        open();
        if (!check(expected(true, false) && host_interactive(), "attachedStaticOpen") ||
            !verify_tray_frame(true)) return false;
        open();
        if (!check(expected(false, false) && !host_interactive(), "attachedStaticDismiss") ||
            !verify_tray_frame(false)) return false;
        *flag = enabled;
        open();
        advance(.08);
        if (!check(expected(true, true), "attachedMotionReenabled")) return false;
        *flag = !enabled;
        advance(.01);
        if (!check(expected(true, false) && host_interactive(), "attachedPolicySettlesOpen")) return false;
        *flag = enabled;
        open();
        advance(.08);
        if (!check(expected(false, true), "attachedPolicyClosing")) return false;
        *flag = !enabled;
        advance(.01);
        if (!check(expected(false, false) && !host_interactive(), "attachedPolicySettlesClosed")) return false;
        *flag = enabled;
    }
    open();
    advance(.10);
    const auto* more = scene_.find("compact.more");
    const auto layout = compact_window_.tray_layout(hwnd_);
    if (!check(more && layout && popup_.ready(), "attachedPointerLayout")) return false;
    const auto rect = scene_.visible_rect(*more);
    const auto projected = motion::tray_pose(*layout, tray_transition_.progress());
    const auto button_x = projected.clip.left + .5 * (rect.left + rect.right) * host_scale() * projected.scale;
    const auto button_y = projected.clip.top + .5 * (rect.top + rect.bottom) * host_scale() * projected.scale;
    POINT point{static_cast<LONG>(std::lround(button_x)), static_cast<LONG>(std::lround(button_y))};
    ScreenToClient(hwnd_, &point);
    const auto down = MAKELPARAM(point.x, point.y);
    if (!check(!consistent_popup_press(WM_LBUTTONDOWN, down), "attachedMotionRejectsStaleHit")) return false;
    SendMessageW(hwnd_, WM_LBUTTONDOWN, 0, down);
    if (!check(expected(true, false) && interaction_.pressed.empty() && !signal_down_ && !GetCapture(),
               "attachedInFlightClick")) return false;
    SendMessageW(hwnd_, WM_LBUTTONUP, 0, down);
    open();
    advance(.5);
    open();
    advance(.1);
    SendMessageW(hwnd_, WM_THEMECHANGED, 0, 0);
    if (!check(expected(true, false), "attachedThemeSettlesOpen")) return false;
    open();
    advance(.5);
    open();
    advance(.1);
    ++local_edit_revision_;
    rebuild();
    if (!check(expected(true, false), "attachedContentSettlesOpen")) return false;
    open();
    advance(.5);
    open();
    advance(.57);
    if (!check(popup_.handed_off() && popup_.layer_alpha() == 255 && expected(true, true),
               "attachedFirstNativePaint")) return false;
    advance(.005);
    const auto late_pose = tray_transition_.progress();
    if (!check(popup_.layer_alpha() < 255 && expected(true, true), "attachedLateHandoff")) return false;
    open();
    if (!check(expected(false, true) && !popup_.handed_off() && popup_.layer_alpha() == 255 &&
               tray_transition_.progress() == late_pose, "attachedReverseLateHandoff")) return false;
    advance(.5);
    open();
    advance(.57);
    advance(.005);
    if (!check(popup_.handed_off() && popup_.layer_alpha() < 255, "trayReverseCoverHandoff") ||
        !covered_close(true, .09)) return false;
    open();
    if (!check(expected(true, true) && !popup_.handed_off(), "attachedReverseMasked")) return false;
    advance(.57);
    POINT title{static_cast<LONG>(12 * host_scale()), static_cast<LONG>(12 * host_scale())};
    ClientToScreen(hwnd_, &title);
    SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(title.x, title.y));
    if (!check(!tray_transition_.live() && !popup_.ready(), "attachedDragSettles")) return false;
    if (!check(compact_window_.dragging(), "attachedDragCaptured")) return false;
    if (compact_window_.dragging()) {
        SendMessageW(hwnd_, WM_NCLBUTTONUP, HTCAPTION, MAKELPARAM(title.x + 64, title.y + 64));
        if (!check(!ui_.anchored && !tray_transition_.opening() && !compact_window_.dragging(),
                   "attachedDragDetaches") || !verify_material(3)) return false;

        // A release without an intermediate move fits the content immediately.
        // Repeat with capture held: the detached caption must already fit, and
        // the native resize border must not shift the grip on the second move.
        hide_to_tray();
        open();
        advance(1);
        if (!check(expected(true, false) && !scene_.find("compact.close"), "dragStartsAttached")) return false;
        const bool drag_film = smoke_option(L"SZUCONNECT_SMOKE_DRAG");
        if (smoke_option(L"SZUCONNECT_SMOKE_DRAG_DARK")) {
            app_->set_appearance(Appearance::dark);
            rebuild();
        }
        const auto px = [scale = host_scale()](int dip) { return std::lround(dip * scale); };
        POINT grip{px(12), px(12)};
        if (!ClientToScreen(hwnd_, &grip)) return false;
        const POINT first{grip.x - px(26), grip.y - px(68)};
        const POINT second{grip.x - px(52), grip.y - px(120)};
        const auto pointer = [this](UINT msg, POINT screen) {
            if (!ScreenToClient(hwnd_, &screen)) return false;
            SendMessageW(hwnd_, msg, msg == WM_MOUSEMOVE ? MK_LBUTTON : 0, MAKELPARAM(screen.x, screen.y));
            return true;
        };
        const bool glass_at_down = canvas_.has_backdrop();
        const auto tint_at_down = scene_.backdrop(palette_, glass_at_down);
        int reference = 0;
        DragBackdrop backing;
        const auto sample_drag = [&](const char* stage, POINT cursor, RECT& client, bool detached, bool held) {
            if (!verify_tray_frame(!detached)) return false;
            const auto tint = scene_.backdrop(palette_, canvas_.has_backdrop());
            if (!check(glass_at_down == canvas_.has_backdrop() && tint.a == tint_at_down.a &&
                       tint.r == tint_at_down.r && tint.g == tint_at_down.g && tint.b == tint_at_down.b,
                       "dragKeepsPanelTint")) return false;
            if (ui_.anchored == detached || compact_window_.dragging() != held || (GetCapture() == hwnd_) != held ||
                !host_interactive() || scene_.layers.empty() || popup_.ready() ||
                bool(scene_.find("compact.close")) != detached) return false;
            const auto frames = smoke_result_.render_frames;
            RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
            if (smoke_result_.render_frames == frames || !GetClientRect(hwnd_, &client)) return false;
            POINT origin{};
            if (!ClientToScreen(hwnd_, &origin)) return false;
            OffsetRect(&client, origin.x, origin.y);
            if (detached) {
                const auto hit = [&](int x, int y) {
                    return SendMessageW(hwnd_, WM_NCHITTEST, 0, MAKELPARAM(x, y));
                };
                const int mid = (client.left + client.right) / 2;
                const int side = (client.top + client.bottom) / 2;
                RECT frame{};
                if (!check(GetWindowRect(hwnd_, &frame) && EqualRect(&frame, &client) &&
                           hit(mid, client.top + px(12)) == HTCAPTION &&
                           hit(client.left + 1, side) == HTLEFT && hit(client.right - 2, side) == HTRIGHT &&
                           hit(mid, client.bottom - 2) == HTBOTTOM && hit(mid, client.top + 1) == HTTOP &&
                           hit(client.right - 2, client.bottom - 2) == HTBOTTOMRIGHT, "dragEdgeToEdgeResize")) return false;
            }
            if (smoke_option(L"SZUCONNECT_SMOKE_GLASS")) {
                if (!detached && !backing.show(hwnd_, client, px(168))) return false;
                const int delta = backing.sample(hwnd_, client);
                std::printf("material=%s transmission=%d glass=%d blur=%d type=%d\n", stage, delta,
                            int(canvas_.has_backdrop()), int(untinted_blur_), backdrop_requested_);
                std::fflush(stdout);
                if (!detached) reference = delta;
                if (!check(glass_at_down && delta >= 12 && std::abs(delta - reference) <= 12,
                           "dragCompositedGlass")) return false;
            }
            const auto& page = scene_.layers.front();
            const float height = height_dip();
            const auto needed = compact_content_height(scene_, ui_, false);
            const auto fits = [&](const char* id) {
                const auto* item = scene_.find(id);
                if (!item) return false;
                const auto r = scene_.visible_rect(*item);
                const float x = (r.left + r.right) / 2, y = r.bottom - 1;
                return r.bottom > r.top && r.top >= 0 && r.bottom <= height + .01f &&
                    scene_.contains_widget(*item, x, y) && (!item->enabled || scene_.hit(x, y) == item);
            };
            const bool complete = height + .01f >= needed && scene_.compact_footer_height > 0 &&
                page.viewport.top + page.content_height <= page.viewport.bottom + .01f &&
                std::abs(page.viewport.bottom + scene_.compact_footer_height - height) < .01f &&
                fits("home.autoLogin") && fits("home.refresh");
            if (drag_film || !complete) {
                std::printf("drag=%s left=%ld top=%ld w=%ld h=%ld x=%ld y=%ld client=%.2f needed=%d viewport=%.2f body=%.2f footer=%.2f held=%d complete=%d\n",
                    stage, client.left, client.top, client.right - client.left, client.bottom - client.top,
                    cursor.x, cursor.y, height, needed, page.viewport.bottom - page.viewport.top, page.content_height,
                    scene_.compact_footer_height, int(held), int(complete));
                std::fflush(stdout);
            }
            if (drag_film) {
                // Present the fixed pose for the recorder without mixing hardware
                // pointer moves into the isolated capture sequence.
                const auto until = motion_clock() + (detached && smoke_option(L"SZUCONNECT_SMOKE_VIEW_DRAG") ? 4. : .6);
                while (motion_clock() < until) {
                    MSG paint{};
                    if (PeekMessageW(&paint, hwnd_, WM_PAINT, WM_PAINT, PM_REMOVE)) {
                        if (paint.message == WM_QUIT) { PostQuitMessage(static_cast<int>(paint.wParam)); return false; }
                        DispatchMessageW(&paint);
                    } else MsgWaitForMultipleObjectsEx(0, nullptr, 16, QS_SENDMESSAGE, MWMO_INPUTAVAILABLE);
                }
            }
            return complete;
        };
        struct DragSizes {
            int count = 0;
            int first = 0;
            int first_outer = 0;
            RECT first_client{};
            bool border_after_paint = false;
            bool glass_before_move = false;
            MainWindow* owner = nullptr;
            bool first_paint = false;
            const DragBackdrop* backing = nullptr;
            int transition = -1;
            static LRESULT CALLBACK observe(HWND host, UINT message, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data) {
                auto& sample = *reinterpret_cast<DragSizes*>(data);
                if (message == WM_WINDOWPOSCHANGING && lp && !sample.first_outer) {
                    const auto& pos = *reinterpret_cast<const WINDOWPOS*>(lp);
                    if (!(pos.flags & SWP_NOSIZE))
                        sample.glass_before_move = sample.owner->ui_.anchored && sample.owner->scene_.flyout &&
                            !(GetWindowLongPtrW(host, GWL_STYLE) & WS_THICKFRAME);
                }
                if (message == WM_STYLECHANGING && wp == static_cast<WPARAM>(GWL_STYLE) && lp) {
                    const auto& style = *reinterpret_cast<const STYLESTRUCT*>(lp);
                    if ((style.styleNew & WS_THICKFRAME) && !(style.styleOld & WS_THICKFRAME))
                        sample.border_after_paint = sample.first_paint;
                }
                if (message == WM_SIZE && wp != SIZE_MINIMIZED) {
                    if (++sample.count == 1) {
                        sample.first = HIWORD(lp);
                        const auto frames = sample.owner->smoke_result_.render_frames;
                        const auto result = DefSubclassProc(host, message, wp, lp);
                        const auto& scene = sample.owner->scene_;
                        const auto* footer = scene.find("home.autoLogin");
                        POINT origin{};
                        sample.first_paint = GetClientRect(host, &sample.first_client) && ClientToScreen(host, &origin) &&
                            OffsetRect(&sample.first_client, origin.x, origin.y) &&
                            sample.owner->smoke_result_.render_frames > frames &&
                            scene.find("compact.close") && !sample.owner->ui_.anchored && footer &&
                            scene.visible_rect(*footer).bottom <= sample.owner->height_dip() + .01f;
                        // Hold this frame across composition, before the outer drag handler can redraw.
                        if (sample.backing && sample.first_paint)
                            sample.transition = sample.backing->sample(host, sample.first_client);
                        return result;
                    }
                }
                if (message == WM_WINDOWPOSCHANGED && lp && !sample.first_outer) {
                    const auto& pos = *reinterpret_cast<const WINDOWPOS*>(lp);
                    if (!(pos.flags & SWP_NOSIZE)) sample.first_outer = pos.cy;
                }
                return DefSubclassProc(host, message, wp, lp);
            }
        } sizes;
        sizes.owner = this;
        RECT attached{}, one{}, two{}, released{};
        SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, MAKELPARAM(grip.x, grip.y));
        if (!check(sample_drag("down", grip, attached, false, true), "dragAnchoredCapture") ||
            !check(SetWindowSubclass(hwnd_, DragSizes::observe, 69, reinterpret_cast<DWORD_PTR>(&sizes)) != FALSE,
                   "dragObserveSizes")) return false;
        if (backing.window && smoke_option(L"SZUCONNECT_SMOKE_TRANSITION")) sizes.backing = &backing;
        const auto* before_menu = scene_.find("compact.more");
        if (!check(before_menu != nullptr, "dragAttachedMenu")) return false;
        const auto attached_menu = before_menu->rect;
        if (drag_film) exercise_controls_ = true;
        const bool track_drop = drag_film && control_motion_allowed();
        const auto paints = smoke_result_.render_frames;
        const bool detached = pointer(WM_MOUSEMOVE, first);
        RemoveWindowSubclass(hwnd_, DragSizes::observe, 69);
        const bool painted = smoke_result_.render_frames > paints;
        if (sizes.backing) {
            std::printf("first composite=%d reference=%d\n", sizes.transition, reference);
            if (!check(sizes.transition >= 12 && std::abs(sizes.transition - reference) <= 12, "dragFirstComposite")) return false;
        }
        if (track_drop && detached) {
            const auto until = motion_clock() + .5;
            float last = attached_menu.top;
            unsigned samples = 0;
            for (;;) {
                const auto* menu = scene_.find("compact.more");
                const auto* close = scene_.find("compact.close");
                if (!check(menu && close, "dragCaptionPresent")) return false;
                const float y = menu->rect.top + menu->look.dy;
                if (!check(menu->rect.left + menu->look.dx == attached_menu.left &&
                           y >= last && y <= menu->rect.top && scene_.hit(attached_menu.left + 16, y + 16) == menu &&
                           (close->look.alpha < .8f || y >= close->rect.bottom), "dragMenuStaysRight")) return false;
                if (y != last) {
                    ++samples;
                    std::printf("menu x=%.1f y=%.2f close=%.2f\n", menu->rect.left, y, close->look.alpha);
                }
                last = y;
                if ((y == menu->rect.top && close->look.alpha == 1) || motion_clock() > until) {
                    if (!check(samples > 1 && y == menu->rect.top && close->look.alpha == 1,
                               "dragMenuSettles")) return false;
                    break;
                }
                MSG msg{};
                if (PeekMessageW(&msg, hwnd_, CompactWindow::frame_message, CompactWindow::frame_message, PM_REMOVE) ||
                    PeekMessageW(&msg, hwnd_, WM_PAINT, WM_PAINT, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) { PostQuitMessage(static_cast<int>(msg.wParam)); return false; }
                    DispatchMessageW(&msg);
                } else Sleep(1);
            }
        }
        if (drag_film) exercise_controls_ = false;
        if (!check(detached && sample_drag("held1", first, one, true, true), "dragFirstHeldFooter")) return false;
        RECT settled{};
        const bool single_fit = GetWindowRect(hwnd_, &settled) && sizes.first_outer == one.bottom - one.top &&
                                sizes.count == 1 && sizes.first == one.bottom - one.top;
        if (drag_film || !single_fit || !painted)
            std::printf("detach sizes=%d first=%d held=%ld outer=%d final=%ld painted=%d\n", sizes.count, sizes.first,
                        one.bottom - one.top, sizes.first_outer, settled.bottom - settled.top, int(painted));
        if (!check(sizes.glass_before_move, "dragPreservesFlyoutUntilMove") ||
            !check(sizes.border_after_paint && (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME),
                   "dragAddsFrameAfterFirstPaint") ||
            !check(EqualRect(&sizes.first_client, &one), "dragKeepsClientWhenAddingBorder") ||
            !check(single_fit, "dragNoIntermediateHeight") || !check(painted, "dragPaintBeforeReturning") ||
            !check(sizes.first_paint, "dragPaintDuringFirstResize")) return false;
        const auto drag_builds = smoke_scene_builds_;
        if (!check(pointer(WM_MOUSEMOVE, second) && sample_drag("held2", second, two, true, true), "dragSecondHeldFooter") ||
            !check(smoke_scene_builds_ == drag_builds, "dragHeldStableLayout") ||
            !check(std::abs((two.left - one.left) - (second.x - first.x)) <= 1 &&
                   std::abs((two.top - one.top) - (second.y - first.y)) <= 1, "dragKeepsClientGrip") ||
            !check(pointer(WM_LBUTTONUP, second) && sample_drag("up", second, released, true, false), "dragReleasedFooter") ||
            !check(std::abs((released.bottom - released.top) - (two.bottom - two.top)) <= 1,
                   "dragReleaseKeepsHeldHeight")) return false;
        transparency_allowed_ = false;
        update_popup_backdrop();
        if (!check(!canvas_.has_backdrop(), "opaqueFallback")) return false;
    }
    hide_to_tray();
    if (!check(!IsWindowVisible(hwnd_) && !(GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_THICKFRAME) &&
               (GetWindowLongPtrW(hwnd_, GWL_EXSTYLE) & WS_EX_TOOLWINDOW), "dragRetiresDetachedFrame")) return false;
    tray_transition_ = {};
    if (exercise_animation()) {
        exercise_controls_ = true;
        refresh_transparency();
        wchar_t capture_flag[2]{};
        const bool film = GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_FILM", capture_flag, 2) == 1 &&
                          capture_flag[0] == L'1';
        if (film) {
            std::fprintf(stdout, "begin tray film\n");
            std::fflush(stdout);
            Sleep(100);
        }
        const bool outside = film && GetEnvironmentVariableW(L"SZUCONNECT_SMOKE_OUTSIDE", capture_flag, 2) == 1 &&
                             capture_flag[0] == L'1';
        const auto run = [&](bool opening, bool halfway) {
            const bool reversing = tray_transition_.live();
            const double start = motion_clock();
            if (outside && halfway) {
                // The film fixture activates its own covering window.
                while (!tray_transition_.live() && motion_clock() - start < 1.5)
                    if (!pump_animation()) return false;
                std::printf("external cover: dismissal=%d pending=%d wait=%.1f ms\n",
                            int(tray_transition_.live()), int(dismiss_after_ != 0), 1000 * (motion_clock() - start));
            } else {
                SendMessageW(hwnd_, kMsgTray, 0, NIN_SELECT);
            }
            if (!expected(opening, true)) return false;
            auto previous = tray_transition_.progress().expand;
            const auto turn = motion_clock();
            double first_ms = 0, first_extent = 0;
            TrayPumpTiming queue;
            FrameTiming queued;
            bool travelling = !reversing;
            int changes = 0, glass_frames = 0;
            double handoff = 0, handoff_ms = 0;
            double previous_time = turn, max_gap = 0, gap_at = 0;
            double max_active_gap = 0, cleanup = 0, before_draw = 0, draw = 0, after_draw = 0;
            double previous_extent = 0, current_extent = 0;
            while (tray_transition_.live()) {
                if (!pump_animation(changes ? nullptr : &queue) || motion_clock() - start > 2) return false;
                const auto e = tray_transition_.progress().expand;
                if (e == previous) continue;
                if (!std::isfinite(e) || e < 0 || e > 1) return false;
                // A reversal preserves incoming velocity until the single turning point.
                if (opening ? e > previous : e < previous) travelling = true;
                else if (travelling || motion_clock() - turn > design::Flight::glide) return false;
                const double frame_time = motion_clock();
                if (popup_.handed_off() && !handoff) {
                    queue.handoff(previous_time, smoke_frame_.start, frame_time);
                    handoff = frame_time - start;
                    handoff_ms = (frame_time - previous_time) * 1000;
                }
                if (!changes) {
                    first_ms = 1000 * (frame_time - turn);
                    first_extent = e;
                    queued = smoke_frame_;
                }
                if (changes && tray_transition_.live()) max_active_gap = std::max(max_active_gap, frame_time - previous_time);
                if (!tray_transition_.live()) cleanup = smoke_frame_.end - smoke_frame_.start;
                if (changes && frame_time - previous_time > max_gap) {
                    before_draw = smoke_frame_.start - previous_time;
                    draw = smoke_frame_.painted - smoke_frame_.start;
                    after_draw = frame_time - smoke_frame_.painted;
                    previous_extent = previous;
                    current_extent = e;
                    max_gap = frame_time - previous_time;
                    gap_at = frame_time - start;
                }
                previous_time = frame_time;
                if (popup_.motion_glass_visible()) ++glass_frames;
                previous = e;
                ++changes;
                if (halfway && motion_clock() - (outside ? turn : start) >= .12) break;
            }
            // Keep formatted output out of the frame budget.
            if (changes && opening && !reversing) report_opening(queued, turn + first_ms / 1000);
            std::fprintf(stdout, "tray=%s partial=%d changes=%d elapsed=%.1f ms material=%d glassFrames=%d maxGap=%.1f ms at %.1f ms handoffGap=%.1f ms setup=%.1f ms nextGap=%.1f ms nextExtent=%.5f\n",
                         opening ? "open" : "close", int(halfway), changes, 1000 * (previous_time - start),
                         int(canvas_.has_backdrop()), glass_frames, max_gap * 1000, gap_at * 1000, handoff_ms,
                         1000 * (turn - start), first_ms, first_extent);
            if (film) {
                std::printf("peak wait=%.2f draw=%.2f tail=%.2f extent=%.5f->%.5f activeMax=%.2f cleanup=%.2f\n",
                    before_draw * 1000, draw * 1000, after_draw * 1000, previous_extent, current_extent,
                    max_active_gap * 1000, cleanup * 1000);
            }
            queue.report(smoke_open_.layer);
            if (film && opening && !halfway) {
                const double until = motion_clock() + (outside && !reversing ? .045 : .34);
                while (motion_clock() < until) if (!pump_animation()) return false;
            }
            return travelling && changes > 1 && expected(opening, halfway) && (!opening || verify_material(3));
        };
        if (!check(run(true, false), "liveTrayOpen") || !check(run(false, true), "liveTrayPartial") ||
            !check(run(true, false), "liveTrayReverse") || !check(run(false, false), "liveTrayClose")) return false;
        if (film) Sleep(100);
        exercise_controls_ = false;
        tray_transition_ = {};
    }
    exercise_popup_ = false;
    refresh_transparency();
    show_and_focus();
    return check(!popup_.ready() && !tray_transition_.live() && !ui_.anchored && host_interactive() &&
        app_->runtime_evidence().fake_auth_submissions == accepted &&
        app_->runtime_evidence().fake_probe_calls == initial_probes &&
        app_->runtime_evidence().fake_wifi_calls == initial_wifi, "attachedNoSideEffects");
}

void MainWindow::report_opening(const FrameTiming& queued, double end) const {
    const auto& q = smoke_open_;
    const double stamps[] = {q.start, q.anchor, q.fitted, q.scene, q.backdrop, q.rebuilt, q.clock, q.prepare,
        q.clear, q.first, q.shown, q.aligned, q.ready, queued.start, queued.painted, end};
    const char* parts[] = {"anchor", "place", "scene", "blur", "layout", "clock", "compose", "clear",
                           "layer", "show", "align", "ready", "wait", "draw", "tail"};
    std::printf("opening resize=%.2f icon=%.2f moving=%.2f", q.resize_ms,
                1000 * (q.first - q.start), 1000 * ((q.moving ? q.moving : end) - q.start));
    std::printf(" initialExtent=%.7f hostReady=%.2f", q.initial_extent, 1000 * (q.ready - q.start));
    if (q.layer.first.visible) {
        const auto& f = q.layer.first;
        std::printf(" createLayer=%.2f maskHost=%.2f drawLayer=%.2f uploadLayer=%.2f revealLayer=%.2f",
                    1000 * (f.surface - q.clear), 1000 * (f.mask - f.surface), 1000 * (f.drawn - f.mask),
                    1000 * (f.uploaded - f.drawn), 1000 * (f.visible - f.uploaded));
    }
    for (size_t i = 0; i < std::size(parts); ++i)
        std::printf(" %s=%.2f", parts[i], 1000 * (stamps[i + 1] - stamps[i]));
    std::printf(" direct=%.2f directExtent=%.7f glyphRelease=%.2f\n",
                q.direct ? (q.direct - q.start) * 1000 : -1., q.direct_extent,
                q.layer.glyph_release ? (q.layer.glyph_release - q.start) * 1000 : -1.);
}

void MainWindow::smoke_step() {
    if (!offline_smoke_ || owner_ || !app_ || !app_->offline_smoke() || smoke_started_) return;
    auto& failure = smoke_result_.failure;
    if (failure.empty() && (!app_->fake_auth_passed() || app_->snapshot().busy)) return;
    smoke_started_ = true;
    // First projected opening in this process, before UIA, gallery and synthetic
    // time fixtures. Keep the original synchronous film as a separate load test.
    if (failure.empty() && smoke_option(L"SZUCONNECT_SMOKE_LAUNCH")) {
        const int submissions = app_->runtime_evidence().fake_auth_submissions;
        hide_to_tray();
        exercise_popup_ = exercise_controls_ = true;
        refresh_transparency();
        const auto idle = [] {
            const double deadline = motion_clock() + .6;
            MSG pending{};
            do {
                if (!PeekMessageW(&pending, nullptr, 0, 0, PM_NOREMOVE) &&
                    MsgWaitForMultipleObjectsEx(0, nullptr, 12, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_TIMEOUT)
                    return true;
                if (!pump_animation()) return false;
            } while (motion_clock() < deadline);
            return false;
        };
        const auto travel = [this](const char* pass, bool opening, bool partial = false) {
            const bool active = GetActiveWindow() == hwnd_, foreground = GetForegroundWindow() == hwnd_;
            const double start = motion_clock();
            if (!PostMessageW(hwnd_, kMsgTray, 0, NIN_SELECT)) return false;
            while (!tray_transition_.live() || tray_transition_.opening() != opening) {
                if (!pump_animation() || motion_clock() - start > 2) return false;
            }
            if ((IsWindowVisible(hwnd_) != FALSE) != opening || !popup_.ready()) return false;
            const auto turn = motion_clock();
            double previous = tray_transition_.progress().expand, last = turn;
            double first = 0, extent = 0, gap = 0, at = 0, wait = 0, draw = 0, tail = 0;
            double before = 0, after = 0, active_gap = 0, cleanup = 0, handoff = 0;
            int changes = 0, glass = 0;
            TrayPumpTiming queue;
            FrameTiming queued;
            while (tray_transition_.live()) {
                if (!pump_animation(changes ? nullptr : &queue) || motion_clock() - start > 2) return false;
                const auto e = tray_transition_.progress().expand;
                if (e == previous) continue;
                if (!std::isfinite(e) || e < 0 || e > 1) return false;
                const double now = motion_clock(), delta = now - last;
                if (popup_.handed_off() && !handoff) {
                    queue.handoff(last, smoke_frame_.start, now);
                    handoff = delta;
                }
                if (!changes) { first = delta; extent = e; queued = smoke_frame_; }
                else if (delta > gap) {
                    gap = delta; at = now - start;
                    wait = smoke_frame_.start - last;
                    draw = smoke_frame_.painted - smoke_frame_.start;
                    tail = now - smoke_frame_.painted;
                    before = previous; after = e;
                }
                if (changes && tray_transition_.live()) active_gap = std::max(active_gap, delta);
                if (!tray_transition_.live()) cleanup = smoke_frame_.end - smoke_frame_.start;
                if (popup_.motion_glass_visible()) ++glass;
                ++changes;
                previous = e;
                last = now;
                if (partial && now - turn >= .12) break;
            }
            if (changes && opening && std::string_view(pass) != "reverse") report_opening(queued, turn + first);
            std::printf("tray=%s partial=%d changes=%d elapsed=%.1f ms material=%d glassFrames=%d maxGap=%.1f ms at %.1f ms handoffGap=%.1f ms setup=%.1f ms nextGap=%.1f ms nextExtent=%.5f launch=%s active=%d foreground=%d nextTotal=%.1f ms\n",
                opening ? "open" : "close", int(partial), changes, (last - start) * 1000, int(canvas_.has_backdrop()), glass,
                gap * 1000, at * 1000, handoff * 1000, (turn - start) * 1000, first * 1000, extent,
                pass, int(active), int(foreground), (turn - start + first) * 1000);
            std::printf("peak wait=%.2f draw=%.2f tail=%.2f extent=%.5f->%.5f activeMax=%.2f cleanup=%.2f\n",
                wait * 1000, draw * 1000, tail * 1000, before, after, active_gap * 1000, cleanup * 1000);
            queue.report(smoke_open_.layer);
            return changes > 1 && tray_transition_.live() == partial && popup_.ready() == partial &&
                tray_transition_.opening() == opening && (IsWindowVisible(hwnd_) != FALSE) == opening;
        };
        std::puts("begin tray launch");
        const bool idle_launch = smoke_option(L"SZUCONNECT_SMOKE_IDLE");
        if (idle_launch) {
            const double start = motion_clock();
            popup_.warm_up(hwnd_, canvas_, palette_);
            std::printf("idleRenderer=%.1f ms\n", (motion_clock() - start) * 1000);
            if (popup_.ready() || IsWindowVisible(hwnd_)) failure = "idleRendererVisible";
        }
        const bool ok = failure.empty() && idle() && travel(idle_launch ? "idle" : "cold", true) && idle() && travel("ordinary", false) &&
            idle() && travel("warm", true) && idle() && travel("partial", false, true) &&
            travel("reverse", true) && idle() && travel("final", false);
        if (popup_.ready()) finish_popup(false);
        exercise_controls_ = exercise_popup_ = false;
        tray_transition_ = {};
        refresh_transparency();
        if (!ok || app_->runtime_evidence().fake_auth_submissions != submissions) {
            if (failure.empty()) failure = "postedTrayLaunch";
        }
        else show_and_focus();
        std::puts("end tray launch");
        std::fflush(stdout);
    }
    if (failure.empty() && !capture_compact_scenes())
        failure = "compactScene" + std::to_string(smoke_result_.checked_layouts);
    if (failure.empty() && !verify_smoke_window_presentation() && failure.empty()) failure = "presentation";
    if (failure.empty() && !check_compact_host() && failure.empty()) failure = "compactHost";
    if (failure.empty() && !check_tray_popup() && failure.empty()) failure = "trayPopup";
    if (failure.empty() && smoke_option(L"SZUCONNECT_SMOKE_INSPECT")) {
        // The normal smoke host rejects all application commands. Allow only
        // the three tab actions on this one, already isolated, settings HWND.
        const auto inspect = [this]() {
            const auto it = tools_.find("settings");
            if (it == tools_.end() || !it->second || app_->snapshot().unsaved_changes) return false;
            auto& window = *it->second;
            const auto handle = window.hwnd_;
            if (!window.offline_smoke_ || window.app_ != app_ || window.owner_ != this || !IsWindow(handle) ||
                IsWindowVisible(handle) || !window.ui_.overlays.empty() || window.ui_.network_edit_pending()) return false;
            const SUBCLASSPROC inspect_tabs = [](HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref) -> LRESULT {
                auto& w = *reinterpret_cast<MainWindow*>(ref);
                const auto select = [&w](const std::string& id) {
                    if (!w.offline_smoke_ || !w.app_ || !w.app_->offline_smoke() || !w.host_interactive() ||
                        !w.ui_.overlays.empty() || w.ui_.tool != "settings") return;
                    if (id == "settings.close") return w.close_tool();
                    if (id != "settings.tab.0" && id != "settings.tab.1" && id != "settings.tab.2") return;
                    const auto* tab = w.scene_.find(id);
                    if (!tab || !tab->enabled || !tab->action || tab->role != Role::tab) return;
                    w.finish_tool_reveal();
                    const auto action = tab->action;
                    action();
                    for (const auto& [key, field] : w.edits_) SendMessageW(field, EM_SETREADONLY, TRUE, 0);
                    std::printf("inspect tab=%d\n", w.ui_.settings_tab);
                    std::fflush(stdout);
                };
                if (msg == kMsgActivateWidget) {
                    while (wp == w.presentation_ && !w.pending_activations_.empty()) {
                        auto id = w.pending_activations_.front();
                        w.pending_activations_.pop_front();
                        select(id);
                    }
                    return 0;
                }
                if (msg == WM_LBUTTONUP) {
                    const auto* hit = w.scene_.hit(GET_X_LPARAM(lp) / w.host_scale(), GET_Y_LPARAM(lp) / w.host_scale());
                    const auto id = w.interaction_.pressed;
                    const bool click = hit && hit->id == id && GetCapture() == h;
                    w.cancel_press();
                    if (click) select(id);
                    return 0;
                }
                if (msg == WM_KEYDOWN) {
                    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
                    if (wp == VK_ESCAPE || (ctrl && wp == 'W')) select("settings.close");
                    else if (wp >= '1' && wp <= '3') select("settings.tab." + std::to_string(wp - '1'));
                    else if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_TAB) {
                        const bool back = wp == VK_LEFT || (wp == VK_TAB && GetKeyState(VK_SHIFT) < 0);
                        select("settings.tab." + std::to_string((w.ui_.settings_tab + (back ? 2 : 1)) % 3));
                    } else if (wp == VK_PRIOR || wp == VK_NEXT || wp == VK_UP || wp == VK_DOWN)
                        w.scroll_by(wp == VK_PRIOR ? -280.f : wp == VK_NEXT ? 280.f : wp == VK_UP ? -48.f : 48.f);
                    return 0;
                }
                if (msg == WM_CHAR || msg == WM_COMMAND || msg == WM_CONTEXTMENU) return 0;
                return DefSubclassProc(h, msg, wp, lp);
            };
            const LONG_PTR original = GetWindowLongPtrW(handle, GWL_EXSTYLE);
            const auto style = [handle](LONG_PTR value) {
                SetWindowLongPtrW(handle, GWL_EXSTYLE, value);
                return SetWindowPos(handle, nullptr, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE |
                    SWP_NOZORDER | SWP_FRAMECHANGED) && GetWindowLongPtrW(handle, GWL_EXSTYLE) == value;
            };
            if (!SetWindowSubclass(handle, inspect_tabs, 62, reinterpret_cast<DWORD_PTR>(&window))) return false;
            hide_to_tray();
            const int submissions = app_->runtime_evidence().fake_auth_submissions;
            bool ok = style((original & ~static_cast<LONG_PTR>(WS_EX_TOOLWINDOW)) | WS_EX_APPWINDOW);
            if (ok) {
                window.exercise_controls_ = window.transparency_allowed_ = true;
                window.update_popup_backdrop();
                window.ui_.settings_tab = 0;
                window.ui_.home_focus = "page.start";
                open_tool("settings", "settings");
                for (const auto& [key, field] : window.edits_) SendMessageW(field, EM_SETREADONLY, TRUE, 0);
                ok = window.host_interactive();
                std::puts("inspect settings ready");
                std::fflush(stdout);
                const auto until = motion_clock() + 90.;
                while (ok && IsWindowVisible(handle) && motion_clock() < until) {
                    MSG key{};
                    if (PeekMessageW(&key, handle, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE)) {
                        if (key.message == WM_QUIT) { PostQuitMessage(static_cast<int>(key.wParam)); ok = false; }
                        else if (key.message == WM_KEYDOWN || key.message == WM_SYSKEYDOWN)
                            SendMessageW(handle, key.message, key.wParam, key.lParam);
                    } else ok = pump_animation();
                }
                if (IsWindowVisible(handle)) window.close_tool();
                for (const auto& [key, field] : window.edits_) SendMessageW(field, EM_SETREADONLY, FALSE, 0);
                window.exercise_controls_ = false;
                window.refresh_transparency();
                window.update_popup_backdrop();
            }
            RemoveWindowSubclass(handle, inspect_tabs, 62);
            if (!style(original)) ok = false;
            show_and_focus();
            std::puts("inspect settings closed");
            return ok && app_->runtime_evidence().fake_auth_submissions == submissions;
        };
        // Exclude only the bounded review period from the regular smoke timeout.
        if (!SetTimer(hwnd_, 20, 90000u + static_cast<UINT>(smoke_timeout_ms_), nullptr) || !inspect() ||
            !SetTimer(hwnd_, 20, static_cast<UINT>(smoke_timeout_ms_), nullptr)) failure = "inspectSettings";
    }
    if (failure.empty() && (!access_ || !access_->verify_retained_provider_disconnect())) failure = "retainedUia";
    struct ExitProbe {
        std::binary_semaphore started{0};
        bool revoked = false;
    };
    auto probe = std::make_shared<ExitProbe>();
    if (failure.empty()) {
        app_->connect(AppController::LoginOrigin::tray);
        const auto queued = app_->context_revision();
        if (!app_->snapshot().busy || app_->snapshot().sleeping) failure = "exitPendingLogin";
        {
            ExitDialogScope dialog(*this);
            SendMessageW(hwnd_, WM_ENDSESSION, FALSE, 0);
        }
        if (app_->context_revision() != queued || !app_->snapshot().busy || app_->snapshot().sleeping)
            failure = "exitDeclinedKeepsPendingLogin";
        UpdateServices fake{
            [] { return UpdateServices::Clock::time_point{}; },
            [](std::string&) { return win::Storage::ReadStatus::missing; },
            [](const std::string&) { return false; },
            [probe, app = app_, queued](const win::HttpRequest&, const CancelToken& token) {
                probe->started.release();
                if (token.wait_for(5)) probe->revoked = app->context_revision() != queued;
                return win::HttpResponse{};
            },
            [](const std::string&) { return false; },
            [] {}
        };
        updates_ = std::make_unique<UpdateService>(std::move(fake), false, "1.0.0");
        if (!updates_->check() || !probe->started.try_acquire_for(std::chrono::seconds(3)))
            failure = "exitUpdateNotBlocked";
    }
    exit_code_ = failure.empty() ? 0 : 1;
    begin_shutdown();
    DestroyWindow(hwnd_);
    if (failure.empty()) {
        if (updates_ || !probe->revoked || !app_->snapshot().sleeping || !app_->fake_auth_passed())
            failure = "exitAdmissionBeforeUpdateJoin";
        else ++smoke_result_.interaction_checks;
    }
}
}  // namespace szu::app
