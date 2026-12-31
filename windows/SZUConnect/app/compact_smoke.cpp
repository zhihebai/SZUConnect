#ifdef SZU_VIEW_TESTING
#include "accessibility.hpp"
#include "views.hpp"
#include "compact_home.hpp"
#include "compact_settings.hpp"
#include "compact_history.hpp"
#include "compact_window.hpp"
#include "info_popover.hpp"
#include "tray.hpp"
#include "tray_popup.hpp"
#include "license_documents.hpp"
#include "shared_copy.hpp"
#include "shared_tokens.hpp"
#include "szu/win/text.hpp"
#include "smoke_options.hpp"
#include "../tests/campus_verification_runtime_tests.hpp"
#include "../tests/compact_proxy_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace szu;
using namespace szu::app;
using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

int checks = 0;
int frames = 0;
std::string stage;
void require(bool pass, const std::string& description) {
    ++checks;
    if (!pass) throw std::runtime_error(stage + " " + description);
}

void checked(HRESULT result, const char* operation) {
    require(SUCCEEDED(result), std::string(operation) + " HRESULT=" + std::to_string(result));
}

enum class Scenario { daily, intro, timeout, dual, longName, readOnly, timeline, sites, enroll, enrollSettings, enrollSaved, setupSave, setupEnable,
                      longFailure, longUnknown, preferences, historyMidnight, cancelEscape, unreadableAccount,
                      galleryGuard, galleryProxy, gallerySupport, gallerySettings };

records::HealthLog midnight_fixture();
records::EventLog midnight_events();

bool first_login(Scenario scenario) {
    return scenario == Scenario::enroll || scenario == Scenario::enrollSettings || scenario == Scenario::enrollSaved;
}

bool fresh_install(Scenario scenario) {
    return first_login(scenario) || scenario == Scenario::intro || scenario == Scenario::setupSave || scenario == Scenario::setupEnable;
}

bool failed_probe(Scenario scenario) {
    return scenario == Scenario::timeout || scenario == Scenario::longFailure;
}

ConnectivityReport sample(ProbeMode mode, bool ok) {
    auto report = ConnectivityReport::simple(ok, ok);
    report.mode = mode;
    report.apple.elapsed = ok ? 0.067 : 2.0;
    report.microsoft.elapsed = ok ? 0.104 : 2.0;
    if (!ok) report.apple.state = report.microsoft.state = EndpointState::timeout;
    if (mode == ProbeMode::complete)
        report.complete_result = ok ? CompleteCheckResult::allPassed : CompleteCheckResult::unavailable;
    return report;
}

records::HealthLog timeline_fixture() {
    const double base = std::floor((AppController::wall_now() - 4000) / 60) * 60 + 20;
    const auto failed = sample(ProbeMode::quick, false);
    const auto online = sample(ProbeMode::quick, true);
    auto cancelled = online;
    cancelled.apple.state = EndpointState::cancelled;
    auto partial = online;
    partial.microsoft.state = EndpointState::timeout;
    auto sites = sample(ProbeMode::complete, true);
    sites.complete_result = CompleteCheckResult::partial;
    records::HealthLog log;
    log.append(records::sample_from(failed, base - 90000));
    log.append(records::sample_from(failed, base));
    log.append(records::sample_from(cancelled, base + 80));
    log.append(records::sample_from({}, base + 140));
    log.append(records::sample_from(partial, base + 599));
    log.append(records::sample_from(failed, base + 1199));
    log.append(records::sample_from(online, base + 1200));
    log.append(records::sample_from(sites, base + 1200, 2, 1));
    log.append(records::sample_from(online, base + 3200));
    log.append(records::sample_from(failed, base + 5000));
    return log;
}

class Services final : public campusverificationruntime::Fake {
public:
    explicit Services(Scenario which)
        : Fake(fresh_install(which) || failed_probe(which) ? "manual" : "recover"), scenario(which) {
        files.erase(L"wifi-recovery.json");
        if (fresh_install(scenario)) {
            files.clear();
            return;
        }
        if (scenario == Scenario::timeline) {
            files[L"health.json"] = json::serialize(timeline_fixture().to_json());
            return;
        }
        if (scenario == Scenario::historyMidnight) {
            files[L"health.json"] = json::serialize(midnight_fixture().to_json());
            files[L"events.json"] = json::serialize(midnight_events().to_json());
            return;
        }
        if (scenario == Scenario::sites) {
            WebsitePreferences prefs;
            prefs.targets = {{"site-a","https://campus.example/",true}, {"site-b","https://library.example/",true},
                             {"site-c","https://unused.example/",false}};
            files[L"websites.json"] = prefs.encode().value();
        }
        NetworkMemory memory("00112233445566778899aabbccddeeff");
        memory.remember(wifi().descriptor, "teaching", true, false, AppController::wall_now(), id);
        NetworkLabels labels;
        labels.update_automatic(id, label());
        if (scenario == Scenario::dual) {
            memory.remember(route().descriptor, "teaching", true, false, AppController::wall_now(), "87654321");
            labels.update_automatic("87654321", {"有线网络", "ethernet", std::nullopt, false});
        }
        files[L"network-memory.json"] = memory.encode();
        files[L"network-labels.json"] = labels.encode();
        records::EventLog events;
        records::HealthLog health;
        const double now = AppController::wall_now();
        for (int i = 40; i > 0; --i) {
            const bool failed = i == 3 || i == 12;
            const double at = now - i * 60;
            events.append(at, failed ? "检测超时" : i % 2 ? "网络连接正常" : "完成联网检测", failed);
            health.append(records::sample_from(sample(i % 2 ? ProbeMode::quick : ProbeMode::complete, !failed), at));
        }
        files[L"events.json"] = json::serialize(events.to_json());
        files[L"health.json"] = json::serialize(health.to_json());
    }
    NetworkLabel label() const {
        const std::string name = (scenario == Scenario::longName || scenario == Scenario::longFailure ||
                                  scenario == Scenario::longUnknown) ?
            "图书馆东区二层自习室靠窗及教学实验楼三楼公共无线网络连接测试" : "SZU_WLAN";
        return {name, "wifi", "SZU_WLAN", false};
    }
    physical::Route wifi() const {
        auto link = route();
        link.identity = changed ? "synthetic-second" : "synthetic-wifi";
        link.interface_key = "synthetic-wireless";
        link.interface_luid = link.interface_index = 22;
        link.display_name = "WLAN";
        link.descriptor.kind = "wifi";
        link.source_ipv4 = "192.0.2.22";
        link.addresses = {link.source_ipv4};
        link.is_system_primary = scenario != Scenario::dual;
        return link;
    }
    physical::Route ethernet() const {
        auto link = route();
        link.display_name = "以太网";
        return link;
    }
    win::NetworkSnapshot capture_network() override {
        auto snapshot = Fake::capture_network();
        const bool dual = scenario == Scenario::dual;
        snapshot.tunnel_known = scenario == Scenario::daily || dual;
        snapshot.access = dual ? "multiple" : "wifi";
        snapshot.tunnel = {dual, dual ? 1 : 0};
        snapshot.path.tunnel = dual;
        snapshot.adapter_names = {"WLAN"};
        if (dual) {
            snapshot.adapter_names.push_back("以太网");
            snapshot.path.interfaces = "以太网、WLAN";
            snapshot.path.physical_candidates = {ethernet()};
            snapshot.path.physical_candidates.push_back(wifi());
            snapshot.path.descriptors.push_back(wifi().descriptor);
        } else {
            snapshot.path.identity = wifi().identity;
            snapshot.path.physical_candidates = {wifi()};
            snapshot.path.descriptors = {wifi().descriptor};
            snapshot.current_label = label();
        }
        return snapshot;
    }
    bool set_expected_physical_route(const std::optional<physical::Route>& attachment) override {
        return attachment && (*attachment == wifi() || (scenario == Scenario::dual && *attachment == ethernet()));
    }
    win::CredentialVault::ReadStatus read_credentials(Credentials& credentials) override {
        if (scenario == Scenario::unreadableAccount) return win::CredentialVault::ReadStatus::failed;
        if (!saved) return win::CredentialVault::ReadStatus::missing;
        return Fake::read_credentials(credentials);
    }
    bool write_credentials(const Credentials& credentials) override {
        ++save_attempts;
        if (!accept_save || !Fake::write_credentials(credentials)) return false;
        saved = true;
        return true;
    }
    bool erase_credentials() override {
        ++erase_attempts;
        if (scenario != Scenario::preferences) return false;
        saved = false;
        return true;
    }
    bool launch_enabled() override { return launched; }
    bool launch_approved() override { return true; }
    bool set_launch(bool enabled) override {
        ++launch_attempts;
        if (!allow_launch) return false;
        launched = enabled;
        return true;
    }
    ConnectivityReport probe(ProbeMode mode, const CancelToken& token) override {
        ++probes;
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (block_probe && !token.cancelled() && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (token.cancelled()) ++cancelled_probes;
        if (first_login(scenario) && !submitted) {
            auto report = ConnectivityReport::simple(false, false);
            report.mode = mode;
            report.apple.state = report.microsoft.state = EndpointState::redirect;
            report.apple.campus_area_hint = report.microsoft.campus_area_hint = CampusPortalHint::teaching;
            report.apple.authentication_required = report.microsoft.authentication_required = true;
            return report;
        }
        return sample(mode, !failed_probe(scenario) && scenario != Scenario::dual);
    }
    std::optional<ConnectivityReport> system_connectivity(ProbeMode mode, const CancelToken&) override {
        ++system_probes;
        return sample(mode, !failed_probe(scenario) && (!first_login(scenario) || submitted));
    }
    WebsiteCheckResult check_website(const std::string& url, bool follow_system, const CancelToken&) override {
        if (follow_system) ++system_sites;
        else ++direct_sites;
        return url.find("campus.") == std::string::npos ? WebsiteCheckResult{"timeout", 0, 8.0}
                                                       : WebsiteCheckResult{"accessible", 200, .082};
    }

    const Scenario scenario;
    bool accept_save = false, saved = !fresh_install(scenario) || scenario == Scenario::enrollSaved;
    bool allow_launch = false, launched = false;
    LoginAttempt attempt(const Credentials& credentials, CampusArea area, const CancelToken& token) override {
        if (!first_login(scenario)) return Fake::attempt(credentials, area, token);
        ++evidence().fake_auth_submissions;
        submitted = area == CampusArea::teaching && (scenario == Scenario::enrollSaved ||
            (credentials.account == "fixture" && credentials.password == "isolated"));
        LoginAttempt result;
        result.outcome = submitted ? Outcome::success : Outcome::rejected;
        result.credential_submission_started = true;
        return result;
    }
    std::atomic<bool> submitted{false};
    std::atomic<bool> block_probe{false};
    std::atomic<int> save_attempts{0}, erase_attempts{0}, launch_attempts{0}, cancelled_probes{0};
    std::atomic<int> system_sites{0}, direct_sites{0};
};

struct Host final : AccessHost {
    explicit Host(HWND hwnd) : window(hwnd), access(*this) {}
    HWND host_window() const override { return window; }
    const Scene& host_scene() const override { return scene; }
    float host_scale() const override { return scale; }
    std::string host_focus() const override { return focus; }
    bool host_interactive() const override { return interactive; }
    void host_set_focus(const std::string& id) override { focus = id; }
    void host_activate(const std::string& id) override { pending = id; }
    ComPtr<IRawElementProviderFragment> node(const std::string& id) {
        ComPtr<IRawElementProviderFragment> fragment;
        fragment.Attach(access.retained_node_for_smoke(id));
        require(fragment.Get() != nullptr, "missing UIA node " + id);
        return fragment;
    }

    HWND window;
    Scene scene;
    float scale = 1;
    bool interactive = true;
    std::string focus, pending;
    Accessibility access;
};

void write_png(IWICImagingFactory* factory, IWICBitmap* image, const fs::path& path, bool transparency = false) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    require(!fs::exists(path), "refuse to overwrite a PNG");
    checked(factory->CreateStream(&stream), "PNG stream");
    checked(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "PNG file");
    checked(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder), "PNG encoder");
    checked(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache), "PNG initialize");
    checked(encoder->CreateNewFrame(&frame, nullptr), "PNG frame");
    checked(frame->Initialize(nullptr), "PNG initialize frame");
    UINT width = 0, height = 0;
    checked(image->GetSize(&width, &height), "PNG size");
    checked(frame->SetSize(width, height), "PNG dimensions");
    auto format = transparency ? GUID_WICPixelFormat32bppBGRA : GUID_WICPixelFormat24bppBGR;
    checked(frame->SetPixelFormat(&format), "PNG format");
    checked(frame->WriteSource(image, nullptr), "PNG pixels");
    checked(frame->Commit(), "PNG frame commit");
    checked(encoder->Commit(), "PNG commit");
}

struct Property {
    Property(IRawElementProviderSimple* provider, PROPERTYID key) {
        checked(provider->GetPropertyValue(key, &value), "UIA property");
    }
    Property(const Property&) = delete;
    ~Property() { VariantClear(&value); }
    bool boolean() const {
        require(value.vt == VT_BOOL, "UIA boolean");
        return value.boolVal != VARIANT_FALSE;
    }
    std::wstring string() const {
        require(value.vt == VT_BSTR && value.bstrVal, "UIA string");
        return value.bstrVal;
    }
    VARIANT value{};
};

template<class T>
ComPtr<T> pattern(IRawElementProviderFragment* fragment, PATTERNID id) {
    ComPtr<IRawElementProviderSimple> simple;
    ComPtr<IUnknown> raw;
    ComPtr<T> result;
    checked(fragment->QueryInterface(IID_PPV_ARGS(&simple)), "UIA simple");
    checked(simple->GetPatternProvider(id, &raw), "UIA pattern");
    require(raw.Get() != nullptr, "UIA missing pattern");
    checked(raw.As(&result), "UIA pattern type");
    return result;
}

void inspect_tree(Host& host) {
    const auto& scene = host.scene;
    reset_accessible_list_builds_for_testing();
    ComPtr<IRawElementProviderFragment> root, current;
    root.Attach(host.access.root_for_testing());
    ComPtr<IRawElementProviderFragmentRoot> tree;
    checked(root.As(&tree), "UIA fragment root");
    checked(root->Navigate(NavigateDirection_FirstChild, &current), "UIA first child");
    std::size_t count = 0;
    std::set<std::string> ids;
    for (const auto& w : scene.widgets) {
        if (w.layer != scene.top_layer() || w.role == Role::none || w.role == Role::field ||
            (w.name.empty() && w.text.empty())) continue;
        const auto key = w.id.empty() ? "auto." + std::to_string(count) : w.id;
        require(current.Get() && ids.insert(key).second, "missing or duplicate UIA id " + key);
        ComPtr<IRawElementProviderSimple> item;
        checked(current.As(&item), "UIA simple");
        const auto id = Property(item.Get(), UIA_AutomationIdPropertyId).string();
        require(id == std::wstring(key.begin(), key.end()), "UIA order " + key);
        require(Property(item.Get(), UIA_NamePropertyId).string() == (w.name.empty() ? w.text : w.name), "UIA name " + key);
        require(Property(item.Get(), UIA_IsEnabledPropertyId).boolean() == w.enabled, "UIA enabled " + key);
        require(Property(item.Get(), UIA_IsKeyboardFocusablePropertyId).boolean() == (w.enabled && w.focusable), "UIA focusable " + key);
        UiaRect bounds{};
        checked(current->get_BoundingRectangle(&bounds), "UIA rectangle");
        const auto r = scene.visible_rect(w);
        const auto view = scene.viewport(w);
        const float visible = w.scrolls ? std::max(0.f, std::min(r.bottom, view.bottom) - std::max(r.top, view.top)) : r.bottom - r.top;
        require(std::abs(bounds.height - visible * host.scale) < .1, "UIA viewport " + key);
        require(Property(item.Get(), UIA_IsOffscreenPropertyId).boolean() == (visible <= 0), "UIA offscreen " + key);
        if (w.focusable && w.enabled) {
            checked(current->SetFocus(), "UIA focus");
            require(host.focus == key && Property(item.Get(), UIA_HasKeyboardFocusPropertyId).boolean(), "UIA focus " + key);
            if (w.action && bounds.width >= 4 && bounds.height >= 4) {
                ComPtr<IRawElementProviderFragment> hit;
                checked(tree->ElementProviderFromPoint(bounds.left + bounds.width / 2, bounds.top + bounds.height / 2,
                    &hit), "UIA point");
                ComPtr<IRawElementProviderSimple> hit_item;
                checked(hit.As(&hit_item), "UIA point provider");
                require(Property(hit_item.Get(), UIA_AutomationIdPropertyId).string() == id, "UIA hit " + key);
            }
        } else require(FAILED(current->SetFocus()), "UIA rejects focus " + key);
        if (w.role == Role::toggle) {
            auto toggle = pattern<IToggleProvider>(current.Get(), UIA_TogglePatternId);
            ToggleState state{};
            checked(toggle->get_ToggleState(&state), "UIA toggle state");
            require(state == (w.checked ? ToggleState_On : ToggleState_Off), "UIA toggle " + key);
        } else if (w.role == Role::tab || w.role == Role::radio) {
            auto tab = pattern<ISelectionItemProvider>(current.Get(), UIA_SelectionItemPatternId);
            BOOL selected = FALSE;
            checked(tab->get_IsSelected(&selected), "UIA selection state");
            require(!!selected == w.checked, "UIA selection " + key);
        } else if ((w.role == Role::button || w.role == Role::link) && w.action) {
            auto button = pattern<IInvokeProvider>(current.Get(), UIA_InvokePatternId);
            if (!w.enabled) require(FAILED(button->Invoke()), "UIA disabled " + key);
        }
        if (w.live) {
            Property live(item.Get(), UIA_LiveSettingPropertyId);
            require(live.value.vt == VT_I4 && live.value.lVal == Polite, "UIA live region " + key);
        }
        ComPtr<IRawElementProviderFragment> next;
        checked(current->Navigate(NavigateDirection_NextSibling, &next), "UIA next");
        current = std::move(next);
        ++count;
    }
    require(count > 0 && !current, "UIA modal tree");
    require(accessible_list_builds_for_testing() <= 1, "UIA sibling traversal avoids rebuilding the list");
    host.focus.clear();
}

bool translated_text(std::wstring_view value) {
    if (value.empty()) return true;
    if (value.find(L"钥匙串") != value.npos || value.find(L"访达") != value.npos ||
        value.find(L"废纸篓") != value.npos || value.find(L"macOS") != value.npos) return false;
    if (value.find(L'.') == value.npos) return true;
    if (value.find_first_not_of(L"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == value.npos &&
        copy::contains(win::narrow(value))) return false;
    for (const auto* prefix : {L"compact.", L"proxyAssistant.", L"proxyAssistantMac.", L"guard.", L"records.",
                               L"settings.", L"tutorial.", L"wifiRecovery.", L"status.", L"guide.", L"account."})
        if (value.find(prefix) != value.npos) return false;
    return true;
}

struct View {
    View(AppController& model, HWND hwnd, IWICImagingFactory* factory, const fs::path& directory)
        : host(hwnd), context{model, ui, hwnd, [] {}, [this](const std::string& value) { opened = value; },
               [this] { if (!ui.overlays.empty()) ui.overlays.pop_back(); }, [](const std::string&) {}},
          imaging(factory), output(directory) {
        require(canvas.init(), "DirectWrite factory");
        ui.compact = true;
        ui.anchored = true;
    }

    const Widget& widget(const std::string& key) const {
        const auto* w = host.scene.find(key);
        require(w && w->layer == host.scene.top_layer(), "missing " + key);
        return *w;
    }

    void click(const std::string& key) {
        const auto& w = widget(key);
        require(w.enabled && w.focusable && w.action, "inactive " + key);
        host.pending.clear();
        auto node = host.node(key);
        if (w.role == Role::toggle)
            checked(pattern<IToggleProvider>(node.Get(), UIA_TogglePatternId)->Toggle(), "UIA toggle");
        else if (w.role == Role::tab || w.role == Role::radio)
            checked(pattern<ISelectionItemProvider>(node.Get(), UIA_SelectionItemPatternId)->Select(), "UIA select");
        else
            checked(pattern<IInvokeProvider>(node.Get(), UIA_InvokePatternId)->Invoke(), "UIA click");
        require(host.pending == key, "UIA dispatch " + key);
        auto callback = w.action;
        host.pending.clear();
        callback();
    }

    void hidden(const std::string& key) {
        ComPtr<IRawElementProviderFragment> fragment;
        fragment.Attach(host.access.retained_node_for_smoke(key));
        require(!fragment, "unexpected UIA node " + key);
    }

    void layout(float width, float height) {
        build_scene(host.scene, canvas, context, width, height);
        host.access.structure_changed();
    }

    void glass_preview(const std::string& name, float width, float height, float text_scale) {
        static const std::set<std::string> examples{
            "daily-home-360", "daily-home-360-win", "daily-history-360", "daily-search-360",
            "daily-campus-360", "daily-access-360", "daily-internet-360", "intro-home-360", "intro-form-360",
            "final-settings-51-login", "final-settings-52-edit", "final-settings-53-detection", "final-settings-54-general",
            "gallery-help-start", "gallery-help-faq-wifi", "gallery-about-product", "gallery-proxy-start-460",
            "gallery-proxy-verge-460", "gallery-memory-forget-current-460", "gallery-memory-rename-460",
            "gallery-guide-03-marks-note-280", "gallery-guide-08-account-note-280"
        };
        if (output.empty() || !examples.contains(name)) return;
        auto scene = host.scene;
        scene.paint_fields = true;
        Interaction focus;
        for (auto& w : scene.widgets) {
            if (w.kind != Kind::field) continue;
            if (w.id == "account.account") w.text = L"test.student";
            if (w.secret || w.id == "account.password") w.text = L"●●●●●●●●";
            if (focus.focused.empty() && w.layer == scene.top_layer()) focus.focused = w.id;
        }
        const auto columns = UINT(std::ceil(width)), rows = UINT(std::ceil(height));
        Canvas preview;
        require(preview.init(&canvas), "preview resources");
        preview.set_compact_type(true);
        preview.set_text_scale(text_scale);
        for (const bool dark : {false, true}) {
            const auto palette = make_palette(dark, false);
            ComPtr<IWICBitmap> pixels;
            checked(imaging->CreateBitmap(columns, rows, GUID_WICPixelFormat32bppPBGRA,
                WICBitmapCacheOnLoad, &pixels), "glass bitmap");
            require(preview.attach_bitmap(host.window, 96, pixels.Get()) && preview.begin(), "glass begin");
            const auto tint = scene.backdrop(palette, true);
            paint(preview, palette, scene, focus, width, height, 0, tint);
            if (scene.guide_note) preview.flyout_rim(palette, width, height);
            require(preview.end(), "glass painted");
            ComPtr<IWICBitmapLock> lock;
            checked(pixels->Lock(nullptr, WICBitmapLockRead | WICBitmapLockWrite, &lock), "glass pixels");
            UINT stride{}, count{};
            BYTE* bytes = nullptr;
            checked(lock->GetStride(&stride), "glass stride");
            checked(lock->GetDataPointer(&count, &bytes), "glass data");
            require(bytes && stride >= columns * 4 && count >= (rows - 1) * stride + columns * 4, "glass size");
            // A fixed, two-tone backing makes accidental opaque rectangles visible on both themes.
            const std::array<int, 3> cool{215, 163, 99}, warm{178, 193, 224};
            UINT translucent = 0;
            for (UINT y = 0; y < rows; ++y) {
                auto* p = bytes + y * stride;
                for (UINT x = 0; x < columns; ++x, p += 4) {
                    translucent += p[3] < 254;
                    const double t = .5 + .5 * std::tanh(5. * (double(x) / columns + .4 * y / rows - .7));
                    for (int i = 0; i < 3; ++i) {
                        const double backing = (cool[i] + (warm[i] - cool[i]) * t) * (dark ? .51 : 1.);
                        p[i] = static_cast<BYTE>(std::min(255L, std::lround(p[i] + (255 - p[3]) * backing / 255)));
                    }
                    p[3] = 255;
                }
            }
            lock.Reset();
            require(translucent > columns, "glass backing remains visible");
            write_png(imaging, pixels.Get(), output / ((dark ? "glass-night-" : "glass-day-") + name + ".png"));
            ++frames;
        }
    }

    void note(float width = 312, const std::string& name = {}, float scale = 1) {
        host.scale = 2;
        canvas.set_dpi(192);
        canvas.set_text_scale(scale);
        host.scene = Scene{};
        const auto height = build_tutorial_note(host.scene, canvas, context, width, 0);
        host.access.structure_changed();
        geometry(width, height);
        if (output.empty() || name.empty()) return;
        ComPtr<IWICBitmap> image;
        checked(imaging->CreateBitmap(UINT(width * 2), UINT(height * 2), GUID_WICPixelFormat32bppBGR,
                                     WICBitmapCacheOnLoad, &image), "tutorial bitmap");
        require(canvas.attach_bitmap(host.window, 192, image.Get()), "tutorial canvas");
        for (bool dark : {false, true}) {
            require(canvas.begin(), "tutorial begin");
            paint(canvas, make_palette(dark, false), host.scene, {}, width, height, 0);
            require(canvas.end(), "tutorial painted");
            write_png(imaging, image.Get(), output / ((dark ? "night-" : "") + name + ".png"));
            ++frames;
        }
        glass_preview(name, width, height, scale);
    }

    void geometry(float width, float height) {
        auto& scene = host.scene;
        const auto targets = scene.focus_order();
        require(!targets.empty(), "focus order");
        for (const auto& w : scene.widgets) {
            require(translated_text(w.text) && translated_text(w.name) && translated_text(w.detail),
                "resource key or wrong platform copy " + w.id);
            if (w.layer != scene.top_layer() || (w.role == Role::none && !w.focusable)) continue;
            const auto& r = w.rect;
            require(r.left >= -.1f && r.right <= width + .1f && r.right > r.left &&
                r.bottom > r.top && std::isfinite(r.bottom), "widget bounds " + w.id);
            if (w.kind == Kind::text && !w.text.empty() && !w.compact) {
                const auto size = canvas.measure(w.text, w.style, r.right - r.left);
                require(size.height <= r.bottom - r.top + .5f, "text clipped " + w.id);
            }
        }
        const auto saved = scene.layers.back().scroll;
        const auto right_saved = scene.right_pane ? scene.right_pane->scroll : 0.f;
        std::set<std::string> keys;
        for (auto* w : targets) {
            const auto& key = w->id;
            require(!key.empty() && keys.insert(key).second && w->enabled && w->layer == scene.top_layer() &&
                (!w->name.empty() || !w->text.empty()), "keyboard target " + key);
            if (!w->action) {
                require(w->role == Role::field, "missing action " + key);
                continue;
            }
            if (w->scrolls) {
                const auto viewport = scene.viewport(*w);
                auto& layer = w->right_pane ? scene.right_pane.value() : scene.layers.back();
                layer.scroll = (w->rect.top + w->rect.bottom - viewport.top - viewport.bottom) / 2;
                scene.clamp_scroll(scene.top_layer());
            }
            const auto r = scene.visible_rect(*w);
            const auto x = (r.left + r.right) / 2;
            const auto y = (r.top + r.bottom) / 2;
            require(x > 0 && x < width && y > 0 && y < height && scene.hit(x, y) == w, "unreachable " + key);
        }
        scene.layers.back().scroll = saved;
        if (scene.right_pane) scene.right_pane->scroll = right_saved;
    }

    void render(std::string name, float width, float height, bool dark = false, float dpi = 192, float text = 1,
                bool high_contrast = false, const std::string& scroll_to = {}) {
        stage = name + " " + std::to_string(static_cast<int>(dpi)) + "dpi " + std::to_string(text);
        host.scale = dpi / 96;
        canvas.set_dpi(dpi);
        canvas.set_text_scale(text);
        for (auto& layer : host.scene.layers) layer.scroll = 0;
        if (host.scene.right_pane) host.scene.right_pane->scroll = 0;
        if (!height) {
            layout(width, 720);
            const auto& layer = host.scene.layers.front();
            const auto needed = std::ceil(host.scene.content_bottom() + host.scene.compact_footer_height);
            height = std::clamp(needed, static_cast<float>(CompactWindow::min_height),
                ui.tool.empty() ? 720.f : static_cast<float>(CompactWindow::utility_limit));
            if (ui.page == Page::records && ui.tool.empty() && ui.overlays.empty() && !ui.tutorial_visible &&
                !ui.auto_login_prompt && !host.scene.right_pane)
                height = std::min(height,std::ceil(layer.viewport.top - host.scene.compact_history_bar.height) + CompactWindow::list_toolbar +
                    CompactWindow::list_height + std::ceil(host.scene.compact_footer_height));
            if (ui.tool == "about") height = std::clamp(needed, 290.f, 490.f);
        }
        const auto pixels_x = static_cast<UINT>(std::ceil(width * host.scale));
        const auto pixels_y = static_cast<UINT>(std::ceil(height * host.scale));
        ComPtr<IWICBitmap> image;
        checked(imaging->CreateBitmap(pixels_x, pixels_y, GUID_WICPixelFormat32bppBGR, WICBitmapCacheOnLoad, &image), "WIC bitmap");
        require(canvas.attach_bitmap(host.window, dpi, image.Get()), "D2D bitmap");
        layout(width, height);
        if (!scroll_to.empty()) {
            auto& scene = host.scene;
            const auto& target = widget(scroll_to);
            const auto clip = scene.viewport(target);
            auto& layer = target.right_pane ? scene.right_pane.value() : scene.layers.back();
            layer.scroll = target.rect.top - clip.top - 8;
            scene.clamp_scroll(scene.top_layer());
            const auto visible = scene.visible_rect(target);
            require(visible.top >= clip.top - .5f && visible.bottom <= clip.bottom + .5f, "scroll target " + scroll_to);
        }
        geometry(width, height);
        inspect_tree(host);
        require(!canvas.update_motion(host.scene, true, true) && !canvas.update_motion(host.scene, false, false), "motion paused");
        canvas.reset_drawn_text_layouts_for_testing();
        require(canvas.begin(), "D2D begin");
        host.scene.paint_fields = true;
        paint(canvas, make_palette(dark, high_contrast), host.scene, {}, width, height, 0);
        require(canvas.end() && canvas.drawn_text_layouts_for_testing(), "D2D painted");
        if (scroll_to.empty() && ui.page != Page::settings && ui.overlays.empty() && ui.tool.empty()) {
            const auto& signal = widget("home.signal");
            const auto r = host.scene.visible_rect(signal);
            const auto viewport = host.scene.viewport(signal);
            require(!signal.scrolls || (r.left >= viewport.left && r.right <= viewport.right),
                "signal cannot be clipped to a single column");
            require(r.left >= 0 && r.right <= width && r.top >= 0 && r.top < height, "visible timeline");
            WICRect selection{static_cast<INT>(r.left * host.scale), static_cast<INT>(r.top * host.scale),
                static_cast<INT>((r.right - r.left) * host.scale), static_cast<INT>((std::min(height, r.bottom) - r.top) * host.scale)};
            const UINT stride = static_cast<UINT>(selection.Width) * 4;
            const UINT size = stride * static_cast<UINT>(selection.Height);
            std::vector<BYTE> colors(size);
            checked(image->CopyPixels(&selection, stride, size, colors.data()), "WIC connection line");
            UINT changes = 0;
            for (UINT i = 4; i < size; i += 4)
                if (colors[i] != colors[0] || colors[i+1] != colors[1] || colors[i+2] != colors[2]) ++changes;
            require(changes > 20, "connection line missing");
        }
        ++frames;
        if (!output.empty() && dpi == 192) {
            write_png(imaging, image.Get(), output / (name + ".png"));
            if (!dark && !high_contrast && !name.starts_with("tray-")) {
                require(canvas.begin(), "night preview begin");
                paint(canvas, make_palette(true, false), host.scene, {}, width, height, 0);
                require(canvas.end(), "night preview end");
                write_png(imaging, image.Get(), output / ("night-" + name + ".png"));
                glass_preview(name, width, height, text);
            }
        }
    }

    Host host;
    Canvas canvas;
    UiState ui;
    std::string opened;
    ViewContext context;
    IWICImagingFactory* imaging;
    fs::path output;
};

#include "../tests/tray_popup_checks.hpp"
#include "../tests/menu_evidence.hpp"
#include "../tests/compact_home_checks.hpp"
#include "../tests/compact_settings_checks.hpp"
#include "../tests/compact_history_checks.hpp"
#include "../tests/compact_guide_checks.hpp"
#include "../tests/compact_guard_gallery.hpp"
#include "../tests/compact_proxy_gallery.hpp"
#include "../tests/compact_support_gallery.hpp"
#include "../tests/compact_settings_gallery.hpp"

void await_report(AppController& app, Services& services, ProbeMode mode) {
    const auto completed = [&] {
        app.on_changed();
        const auto snap = app.snapshot();
        return services.probes > 0 && !snap.busy && snap.last_report && snap.last_report->mode == mode &&
            app.last_checked() && app.system_checked_at() && app.system_checked_mode() == mode && !app.system_connectivity_running();
    };
    wifiruntime::wait_for(completed);
    require(completed(), "injected system and physical reports");
}

void home(View& view) {
    view.render("daily-home-360", 360, 0);
    const auto& panel = view.host.scene;
    const auto& line = view.widget("home.signal");
    require(std::abs(line.rect.top - 65) <= 1 && line.rect.right == 360 && line.rect.bottom - line.rect.top == 44 &&
            std::abs(panel.compact_footer_bottom - 168) <= 1 && !view.widget("home.autoLogin").scrolls,
            "360 DIP panel aligns the 44 DIP signal and bottom controls");
    if (!view.output.empty()) menu_evidence::panels(view);
    popup_frames(view, true, false);
    const auto& headline = view.widget("status.headline");
    require(headline.live && headline.role == Role::status, "headline is a live region");
    require(view.widget("home.autoLogin").checked && view.widget("home.autoLogin").role == Role::toggle, "saved auto login");
    require(!view.widget("home.networkName").text.empty() && !view.widget("home.refresh").name.empty(), "network and last check");
    require(!view.host.scene.find("compact.close") && !view.host.scene.find("account.password"), "collapsed home");
    const auto& menu = view.widget("compact.more");
    const auto attached_menu = menu.rect;
    require(menu.rect.right - menu.rect.left >= 24 && menu.rect.bottom - menu.rect.top >= 24, "menu target size");

    auto node = view.host.node("compact.more");
    auto invoke = pattern<IInvokeProvider>(node.Get(), UIA_InvokePatternId);
    for (const auto* id : {"auto.", "auto.-1", "auto.01", "auto.0junk", "auto.18446744073709551616"})
        view.hidden(id);
    checked(node->SetFocus(), "UIA menu focus");
    view.host.interactive = false;
    require(FAILED(invoke->Invoke()) && FAILED(node->SetFocus()), "hidden host blocks actions");
    view.host.access.invalidate_nodes();
    view.host.interactive = true;
    require(FAILED(invoke->Invoke()) && FAILED(node->SetFocus()) && view.host.pending.empty(), "old reference after show");
    view.host.focus.clear();
    view.render("daily-home-360-dark", 360, 0, true);
    popup_frames(view, true, true);
    view.ui.anchored = false;
    view.render("daily-home-360-win", 360, 0);
    const auto& minimize = view.widget("compact.minimize");
    const auto& maximize = view.widget("compact.maximize");
    const auto& close = view.widget("compact.close");
    require(minimize.rect.right == maximize.rect.left && maximize.rect.right == close.rect.left &&
            close.rect.right == 360 && close.rect.bottom == 31 && view.widget("status.headline").rect.top == 23 &&
            view.widget("compact.more").rect.left == attached_menu.left &&
            view.widget("compact.more").rect.top == attached_menu.top + 24 &&
            std::abs(view.host.scene.compact_footer_bottom - 176) <= 1, "compact detached title and right-aligned menu");
    view.render("daily-home-360-win-dark", 360, 0, true);
    view.ui.anchored = true;
}

void first_run(View& view, Services& services) {
    auto& app = view.context.app;
    require(app.should_start_tutorial(), "a fresh install first opens the guide");
    app.set_tutorial("skipped");
    require(!app.should_start_tutorial(), "leaving the guide prevents another automatic entry");
    app.set_tutorial("completed");
    require(!app.should_start_tutorial(), "completion prevents another automatic entry");
    view.render("intro-home-360", 360, 0);
    require(!app.snapshot().has_saved && !view.widget("home.autoLogin").checked, "fresh install");
    view.click("home.autoLogin");
    view.render("intro-form-360", 360, 0);
    require(!app.snapshot().has_saved && view.ui.auto_login_prompt && view.widget("account.password").secret &&
        !view.widget("account.enable").enabled && !view.widget("account.save").enabled, "empty form before save");
    app.set_draft("student", "simulated-only");
    view.layout(360, 460);
    view.click("account.save");
    require(services.save_attempts == 1 && !app.snapshot().has_saved && view.ui.auto_login_prompt &&
        !view.ui.show_password && view.ui.account_feedback == "account.saveFailed" &&
        app.settings().mode == MonitoringMode::manual, "failed save never enables recovery");
    view.render("intro-save-failure-360", 360, 0);
    require(view.widget("account.enable").enabled && view.widget("account.password").secret, "failed save allows correction");
    view.click("account.enable");
    require(services.save_attempts == 2 && !app.snapshot().has_saved &&
        app.settings().mode == MonitoringMode::manual, "failed save-and-enable preserves the mode");
    view.layout(360, 460);
    view.click("account.show");
    require(view.ui.show_password, "reveal before deferring a failed save");
    const auto revision = app.draft_revision();
    const auto old_enable = view.widget("account.enable").action;
    view.click("account.later");
    view.layout(360, 360);
    old_enable();
    require(!view.ui.auto_login_prompt && !view.ui.show_password && app.snapshot().unsaved_changes &&
        app.snapshot().draft_complete && app.draft_revision() == revision && !app.snapshot().has_saved &&
        app.settings().mode == MonitoringMode::manual && !view.host.scene.find("account.password") &&
        !view.host.scene.find("account.account"), "later retains the failed draft without leaving visible inputs");
    view.click("home.accountDraft");
    view.layout(360, 460);
    old_enable();
    require(view.widget("account.password").secret && view.widget("account.enable").enabled &&
        app.draft().account == "student" && app.draft().password == "simulated-only" && services.save_attempts == 2 &&
        !services.evidence().fake_auth_submissions, "reopen masked with no retry from the old form");
    app.set_draft("", "");
    view.layout(360, 460);
    view.click("account.later");
    view.layout(360, 360);
    require(!view.ui.auto_login_prompt && !app.should_offer_account() && !app.snapshot().unsaved_changes &&
        !view.host.scene.find("home.accountDraft"), "later on an empty form defers the offer");
    for (const auto& entry : services.files) {
        require(entry.second.find("simulated-only") == std::string::npos, "fixture draft stays in memory");
    }
    require(!services.probes && !services.system_probes, "no implicit checks in account form");
    view.ui.page = Page::records;
    view.render("intro-empty-history-360", 360, 0);
    view.widget("records.empty");
}

void cancellation(View& view, Services& services, bool escape) {
    auto& app = view.context.app;
    view.ui = {};
    view.ui.compact = view.ui.anchored = true;
    view.layout(300, 300);
    const int before = services.probes;
    const int cancelled = services.cancelled_probes;
    services.block_probe = true;
    view.click("home.refresh");
    const auto checking = [&] { return services.probes > before && app.snapshot().busy; };
    wifiruntime::wait_for(checking);
    require(checking(), "refresh reaches the fake service");
    if (escape) view.layout(300, 300);
    else view.render("c1-home-300", 300, 0);
    require(!view.host.scene.find("home.refresh") && view.widget("home.cancel").enabled, "replace refresh with cancel");
    view.ui.home_last_check = GetTickCount64();
    view.click("home.cancel");
    require(app.snapshot().busy && services.cancelled_probes == cancelled, "double click cannot cancel a new probe");
    if (escape) {
        require(view.ui.home_presentation.has_value(), "escape captures the active presentation");
        compact_check(view.context, view.ui.home_presentation->revision, true, false, true);
    } else {
        view.ui.home_last_check = 0;
        view.click("home.cancel");
    }
    const auto done = [&] { app.on_changed(); return services.cancelled_probes == cancelled + 1 && !app.snapshot().busy; };
    wifiruntime::wait_for(done);
    require(done() && services.probes == before + 1, "cancel stops the only probe");
    services.block_probe = false;
    if (!escape) view.render("cancelled-home-300", 300, 0);
}

void history(View& view, Services& services) {
    auto& ui = view.ui;
    const auto samples = json::serialize(view.context.app.health().to_json());
    const int previous_checks = services.probes;
    ui.page = Page::records;
    view.render("daily-history-360", 360, 0);
    require(view.widget("records.axis.start").text.ends_with(win::widen(clock_text(view.context.app.health().items().front().time))) &&
        view.widget("records.axis.end").text == T("compact.history.axisNow"), "the timeline labels the first observation and now");
    view.widget("records.filter");
    view.widget("records.export");
    motion::LineInput line;
    configure_history_line(view.context, line);
    require(line.history && line.history->gaps.size() == 2, "two separated failures");
    const auto gap = line.history->gaps.front().id;
    ui.history_hover = 1;
    require(!configure_history_line(view.context, line).empty() && line.marker, "timeline hover");
    const auto record = select_history_gap(ui, gap);
    require(ui.history_selection == gap && !ui.history_hover && !record.empty(), "gap selects correct incident");
    view.render("daily-incident-360", 360, 0);
    require(view.widget(record).control == CompactControl::list_row && view.widget(record).checked,
        "an expanded row uses the selected list style");
    require(close_history_layer(ui) && !ui.history_selection, "back dismisses selection");
    view.layout(300, 500);
    view.click("records.openSearch");
    require(ui.history_searching, "open search");
    view.render("daily-search-360", 360, 0);
    require(view.widget("records.search").role == Role::field, "history search field");
    view.click("records.closeSearch");
    require(!ui.history_searching, "close search");
    ui.history_filter = HistoryFilter::samples;
    view.render("daily-samples-360", 360, 0);
    const auto previous = ui.history_limit;
    view.click("records.more");
    require(ui.history_limit > previous, "history load more");
    view.layout(300, 560);
    const auto& widgets = view.host.scene.widgets;
    const auto item = std::find_if(widgets.begin(), widgets.end(), [](const auto& w) {
        return w.id.starts_with("records.row.") && w.focusable && w.action;
    });
    require(item != widgets.end(), "history sample available");
    require(item->name.find(L"Apple") != std::wstring::npos && item->name.find(L"Microsoft") != std::wstring::npos,
        "readers can distinguish the two results on a sample row");
    const auto key = item->id;
    view.click(key);
    require(ui.history_selection.has_value(), "sample selected");
    view.render("daily-row-360", 360, 0);
    const auto& viewport = view.host.scene.layers.front().viewport;
    require(viewport.bottom - viewport.top + view.host.scene.compact_history_bar.height <=
        CompactWindow::list_toolbar + CompactWindow::list_height + 1,
        "a long list leaves the footer visible within the compact history height limit");
    require(std::none_of(widgets.begin(),widgets.end(),[](const Widget& w) {
        return w.text.find(L"Apple 67 ms") != std::wstring::npos;
    }), "inline successful timings are not repeated in expanded metadata");
    view.click(key);
    require(!ui.history_selection && samples == json::serialize(view.context.app.health().to_json()), "unchanged sample values");
    for (const auto limit : {24u, 32u}) {
        view.layout(300, 560);
        view.click("records.more");
        require(ui.history_limit == limit && !ui.history_offset, "expand up to 32 entries");
    }
    view.layout(300, 560);
    view.click("records.more");
    const auto older_focus = ui.home_focus;
    view.render("daily-older-300", 300, 560);
    require(ui.history_offset == 32 && view.widget(older_focus).focusable &&
        !view.host.scene.find("records.more"), "older records page and focus");
    view.click("records.newer");
    const auto newer_focus = ui.home_focus;
    view.layout(300, 560);
    require(!ui.history_offset && ui.history_limit == 32 && view.widget(newer_focus).focusable &&
        !view.host.scene.find("records.newer"), "newer records restore focus");
    ui.history_limit = previous;
    ui.home_focus.clear();
    ui.history_filter = HistoryFilter::events;
    view.render("daily-events-360",360,0);
    ui.failures_only = true;
    view.render("daily-failures-360",360,0,true);
    require(std::count_if(widgets.begin(),widgets.end(),[](const Widget& w) {
        return w.id.starts_with("records.row.");
    }) == 2, "failure-only mode keeps the two synthetic events");
    ui.failures_only = false;
    ui.history_filter = HistoryFilter::incidents;
    ui.page = Page::connection;
    require(services.probes == previous_checks, "history navigation never starts a probe");
}

void timeline(View& view, Services& services) {
    auto& ui = view.ui;
    ui.page = Page::records;
    ui.history_filter = HistoryFilter::samples;
    view.render("timeline-samples-300", 300, 0);
    require(view.widget("records.health.passed").text == F("compact.history.summary", {{"passed","4"},{"total","6"}}),
        "four reachable rounds among six measured, excluding cancellation and the empty sample");
    motion::LineInput line;
    configure_history_line(view.context, line);
    require(line.history && line.history->samples.size() == 8, "exclude future and expired observations");
    const auto& points = line.history->samples;
    require(points.front() == 0 && points.back() == 1 && points[5] == points[6] &&
        std::abs(points[3] - 599. / 1920.) < 1e-6, "stable equal timestamps and compressed sleep");
    const auto& gaps = line.history->gaps;
    require(gaps.size() == 3 && gaps[0].first == points[0] && gaps[0].last == points[3] &&
        gaps[1].first == points[4] && gaps[2].first == points[6], "599/600s and quick, cancelled, empty and site results");
    for (const auto& item : gaps) {
        auto key = select_history_gap(ui, item.id);
        view.layout(300, 520);
        require(ui.history_filter == HistoryFilter::incidents && ui.history_selection == item.id &&
            view.widget(key).focusable && close_history_layer(ui), "timeline and incident share an identity");
    }
    require(!services.probes && !services.system_probes, "timeline is passive");
}

void stale_confirmations(View& view, Services& services) {
    auto& ui = view.ui;
    auto& app = view.context.app;
    stage = "stale confirmation";
    const auto original = app.snapshot().epoch;
    require(app.current_network_record_id() == services.id, "fixture has one current memory");
    ui.page = Page::settings;
    ui.network_name_id = services.id;
    ui.network_forget_epoch = original;
    ui.network_name_draft = L"Test room";
    const auto label = app.network_display_name(services.id);
    const auto open = [&](const char* sheet) {
        require(ui.overlays.empty(), "previous prompt closed");
        ui.begin_confirmation();
        ui.overlays.emplace_back(sheet);
        view.layout(460, 416);
    };
    const auto unchanged = [&] {
        return !services.erase_attempts && app.snapshot().has_saved &&
            app.current_network_record_id() == services.id && app.network_display_name(services.id) == label;
    };
    const auto check = [&](const char* sheet, const char* action, const char* cancel) {
        open(sheet);
        const auto callback = view.widget(action).action;
        require(callback && view.widget(action).enabled, std::string("initial prompt ") + action);
        auto node = view.host.node(action);
        auto invoke = pattern<IInvokeProvider>(node.Get(), UIA_InvokePatternId);
        view.click(cancel);
        view.layout(460, 416);
        callback();
        require(ui.overlays.empty() && unchanged(), "dismissed prompt is inert");
        open(sheet);
        callback();
        require(FAILED(invoke->Invoke()) && unchanged() && !ui.overlays.empty() && ui.overlays.back() == sheet,
            "old confirmation cannot target the next prompt");
        view.click(cancel);
    };
    check("memoryRename", "memory.nameSave", "memory.nameCancel");
    check("memoryForget", "memory.forgetConfirm", "memory.forgetCancel");
    check("memoryForgetAll", "memory.forgetAllConfirm", "memory.forgetAllCancel");
    check("accountDelete", "account.deleteConfirm", "account.deleteCancel");
    open("accountDelete");
    auto confirm = view.widget("account.deleteConfirm").action;
    app.set_draft("other", "isolated-revision");
    confirm();
    view.layout(460, 416);
    require(unchanged() && !view.widget("account.deleteConfirm").enabled, "account changed with confirmation open");
    view.click("account.deleteCancel");
    app.discard_draft();
    open("memoryForgetAll");
    confirm = view.widget("memory.forgetAllConfirm").action;
    require(ui.network_confirmation_targets && !ui.network_confirmation_targets->empty(), "network list captured");
    ui.network_confirmation_targets->front().second -= 1;
    confirm();
    view.layout(460, 416);
    require(unchanged() && !view.widget("memory.forgetAllConfirm").enabled, "changed memory list is protected");
    view.click("memory.forgetAllCancel");
    open("memoryForget");
    confirm = view.widget("memory.forgetConfirm").action;
    services.changed = true;
    app.refresh_environment();
    require(app.snapshot().epoch != original, "fake physical change");
    confirm();
    view.layout(460, 416);
    const auto records = app.remembered_networks();
    require(records.size() == 1 && records.front().id == services.id && !view.widget("memory.forgetConfirm").enabled,
        "previous network is protected after switching");
}

void details(View& view, Services& services) {
    auto& app = view.context.app;
    view.ui.advanced_network = true;
    view.ui.detail_station = 0;
    view.render("daily-access-360",360,0);
    for (const auto* name : {"network.more","network.environment.access","network.environment.proxy",
         "network.environment.authorization"}) view.widget(name);
    require(!view.host.scene.find("network.environment.campusService") && !view.host.scene.find("network.check"),
        "only the selected station expands on a narrow panel");
    view.click("network.station.access");
    view.layout(360,460);
    require(view.ui.detail_station == -1 && !view.host.scene.find("network.more"),"clicking the open station folds its body");
    view.click("network.station.campus");
    view.render("daily-campus-360",360,0);
    for (const auto* name : {"network.proxyAssistant","network.environment.campusService","network.environment.lastLogin",
         "network.environment.area"}) view.widget(name);
    view.click("network.station.internet");
    view.render("daily-internet-360",360,0);
    tall_popup_frames(view, 856, 134, 195, 101);
    tall_popup_frames(view, 806, 132, 198, 106);
    view.widget("network.comparison.info");
    require(!view.host.scene.find("network.proxyAssistant"), "switching stations closes the previous body");
    for (const std::string path : {"system", "physical"}) {
        const auto prefix = "network.comparison." + path + ".";
        const auto& heading = view.widget(prefix + "heading");
        if (path == "physical" && view.host.scene.find("network.comparison.same")) continue;
        if (!view.host.scene.find("network.comparison.common")) view.widget(prefix + "time");
        for (const std::string field : {"apple", "microsoft"}) {
            const auto& result = view.widget(prefix + field);
            require(result.name.find(heading.text) != std::wstring::npos &&
                result.name.find(field == "apple" ? L"Apple" : L"Microsoft") != std::wstring::npos &&
                result.name.find(result.text) != std::wstring::npos, "spoken result includes its path and endpoint");
        }
    }
    const auto probe = app.settings().probe;
    view.click("network.check");
    await_report(app, services, ProbeMode::complete);
    require(probe == ProbeMode::quick && app.settings().probe == probe &&
        app.snapshot().probe_mode == probe, "one complete round preserves quick preference");
    view.render("daily-internet-complete-360", 360, 0);
    view.ui.advanced_network = false;
}

void website_details(View& view, Services& services) {
    auto& app = view.context.app;
    view.ui.advanced_network = true;
    view.ui.detail_station = 2;
    view.layout(300, 600);
    require(!services.system_sites && !services.direct_sites && !view.host.scene.find("network.websites"),
        "quick checks skip saved websites");
    for (const bool system : {true, false}) {
        if (!system) app.set_website_proxy(false);
        const int before = services.probes;
        view.ui.home_last_check = 0;
        view.layout(300, 600);
        view.click("network.check");
        wifiruntime::wait_for([&] { app.on_changed(); return services.probes > before; });
        await_report(app, services, ProbeMode::complete);
        view.render(system ? "sites-system-360" : "sites-direct-360", 360, 0);
        const auto report = app.internet_report();
        require(report && report->websites.size() == 2 && report->follow_system_proxy == system &&
            services.system_sites == 2 && services.direct_sites == (system ? 0 : 2), "one check per enabled website");
        compact_site_preflight_checks(app, app.snapshot());
        require(!view.host.scene.find("network.login") && !compact_can_force(app, app.snapshot()),
            "a website timeout alone must not offer forced login");
        const auto& header = view.widget("network.websites");
        require(header.text.find(T(system ? "website.strategy.system.title" : "website.strategy.direct.title")) != std::wstring::npos &&
            header.rect.top >= view.widget("network.comparison.physical.microsoft").rect.bottom &&
            view.widget("website.result.site-a").rect.top >= header.rect.bottom &&
            view.widget("website.result.site-b").enabled && !view.host.scene.find("website.result.site-c"),
            "websites have their own policy and group after the comparison");
    }
}

void settings(View& view) {
    auto& ui = view.ui;
    ui.page = Page::settings;
    ui.anchored = false;
    ui.tool = "settings";
    const char* labels[] = {"daily-account-460", "daily-probe-460", "daily-general-460"};
    for (int i = 0; i < 3; ++i) {
        view.render(labels[i], 460, 0);
        const auto& layer = view.host.scene.layers.front();
        require(layer.viewport.bottom == std::min(float(CompactWindow::utility_limit), std::ceil(layer.viewport.top + layer.content_height)) &&
                !view.host.scene.find("settings.back") && view.host.scene.find("settings.close"),
                std::string(labels[i]) + " fits its own content up to the work area limit");
        if (i == 2) {
            auto& scene = view.host.scene;
            const auto& last = view.widget("settings.uninstall");
            scene.layers.front().scroll = layer.content_height;
            scene.clamp_scroll(0);
            require(scene.visible_rect(last).bottom <= layer.viewport.bottom &&
                    scene.visible_rect(last).top >= layer.viewport.top, "general last action scrolls into view");
            scene.layers.front().scroll = 0;
        } else require(layer.content_height <= layer.viewport.bottom - layer.viewport.top + .5f,
                       std::string(labels[i]) + " ordinary page should fit without scrolling");
        const auto key = "settings.tab." + std::to_string(i);
        const auto& tab = view.widget(key);
        require(tab.role == Role::tab && tab.checked && tab.step && ui.settings_tab == i, "selected settings tab");
        if (i == 0) {
            require(view.widget("account.change").enabled && !view.host.scene.find("account.password") &&
                    !view.host.scene.find("account.account"), "saved account stays collapsed");
            view.widget("settings.automatic");
            view.widget("wifi.autoJoin");
            view.widget("settings.guard.disclosure");
            require((view.host.scene.find("wifi.powerOn") != nullptr) == view.context.app.wifi_preferences().auto_join,
                    "the Wi-Fi radio switch only appears once finding is on");
        } else if (i == 1) {
            view.widget("settings.background");
            view.widget("settings.proxyAssistant");
            view.widget("internet.url");
            require(view.context.app.website_targets().empty() == !view.host.scene.find("internet.strategy"),
                    "only stored websites need a proxy selection");
            require(view.widget("probe.mode").text == T("fluent.mode.quick"), "quick remains default");
        } else {
            for (const auto* id : {"settings.launch", "settings.help", "settings.about", "settings.taskbar",
                "settings.notifications", "settings.export", "settings.deleteAccount", "settings.uninstall"}) view.widget(id);
            require(!view.widget("settings.updates.test").enabled && !view.widget("settings.updates.check").enabled &&
                !view.widget("settings.updates.auto").enabled, "offline update controls disabled");
        }
        auto step = tab.step;
        if (i == 0) {
            view.click("account.change");
            view.render("daily-edit-account-460", 460, 0);
            require(view.widget("account.account").role == Role::field && view.widget("account.password").secret, "account fields");
            view.hidden("account.password");
            view.click("account.discard");
            view.layout(460, 472);
            view.widget("guard.area");
            view.click("settings.guard.disclosure");
            view.layout(460, 416);
            view.widget("guard.memory");
            auto pause = view.widget("guard.pause").action;
            require(pause && !view.context.app.snapshot().paused, "guard controls available");
            view.click("settings.guard.disclosure");
            view.layout(460, 416);
            pause();
            require(!view.context.app.snapshot().paused && !view.host.scene.find("guard.pause"),
                "collapsed guard rejects a stale pause");
        }
        step(1);
        require(ui.settings_tab == (i + 1) % 3, "keyboard tab cycle");
    }
    view.layout(460, 416);
    view.click("settings.tab.2");
    require(ui.settings_tab == 2, "UIA selects settings");
}

void support(View& view) {
    auto& ui = view.ui;
    ui.page = Page::connection;
    ui.tool = "help";
    view.render("daily-help-400", 400, 660);
    view.widget("help.close");
    view.widget("help.faq.deviceLimit");
    view.click("help.quickStart.disclosure");
    require(ui.help_quick_start_expanded, "show quick start");
    view.layout(400, 580);
    view.widget("help.quickStart.step.0.title");
    view.hidden("help.quickStart.tutorial");
    view.click("help.faq.deviceLimit");
    view.layout(400, 580);
    view.widget("help.faq.deviceLimit.answer");
    view.hidden("help.faq.vpn.answer");
    ui.help_search = L"tun";
    view.render("daily-help-search-400", 400, 580);
    view.widget("help.faq.vpn.answer");
    view.click("help.faq.vpn");
    view.layout(400, 580);
    view.hidden("help.faq.vpn.answer");
    view.click("help.search.clear");
    require(view.opened == "clearHelpSearch", "clear FAQ search command");
    ui.help_search = L"unmatched-fixture-1234";
    view.layout(400, 580);
    view.widget("help.search.empty");
    view.hidden("help.faq.vpn");
    ui.help_search.clear();
    view.layout(400, 580);
    view.widget("help.faq.deviceLimit.answer");
    view.hidden("help.faq.vpn.answer");
    ui.tool = "about";
    view.render("initial-about-264", 264, 290);
    view.render("daily-about-264", 264, 0);
    view.render("daily-about-400", 400, 600);
    view.widget("about.close");
    require(!view.widget("about.feedback.copy").enabled, "offline clipboard disabled");
    view.hidden("about.checkUpdates");
    view.hidden("about.deleteAccount");
    view.hidden("about.uninstall");
    view.click("about.licenses.disclosure");
    require(ui.licenses_expanded, "show license list");
    for (const auto& doc : license_documents()) {
        const std::string id = doc.id;
        view.layout(400, 600);
        view.click("about.license." + id);
        view.layout(400, 600);
        require(!doc.text.empty() && !view.widget("about.license.text." + id).text.empty(), "bundled text " + id);
        view.widget("about.license.copy." + id);
        view.click("about.license." + id);
    }
    ui.tool = "settings";
    ui.page = Page::settings;
    ui.settings_tab = 2;
    ui.begin_confirmation();
    ui.overlays = {"accountDelete"};
    view.layout(460, 600);
    auto close = view.host.node("account.deleteCancel");
    auto invoke = pattern<IInvokeProvider>(close.Get(), UIA_InvokePatternId);
    view.hidden("about.checkUpdates");
    view.click("account.deleteCancel");
    view.layout(460, 600);
    require(ui.overlays.empty() && ui.tool == "settings", "cancel returns to general settings");
    require(FAILED(invoke->Invoke()) && FAILED(close->SetFocus()) && view.host.pending.empty(), "a stale dialog button is blocked");
    view.widget("settings.deleteAccount");
    ui.begin_confirmation();
    ui.overlays = {"settingsDirty"};
    view.layout(460, 600);
    require(FAILED(invoke->Invoke()) && FAILED(close->SetFocus()) && view.host.pending.empty(), "stale cancel cannot dismiss a different confirmation");
    view.click("settings.dirty.cancel");
    require(ui.overlays.empty() && ui.settings_tab == 2, "fresh cancel returns one level");
}

void matrix(View& view) {
    for (float dpi : {96.f, 120.f, 144.f, 168.f, 192.f}) {
        view.ui = {};
        view.ui.compact = true;
        view.ui.anchored = true;
        const bool dark = dpi == 120 || dpi == 168 || dpi == 192;
        const float text = 1.5f;
        view.render("large-home-300", 300, 0, dark, dpi, text);
        view.ui.page = Page::records;
        view.render("large-history-300", 300, 530, dark, dpi, text);
        if (dpi == 192) {
            tall_popup_frames(view, 1060, 143, 187, 81);
            tall_popup_frames(view, 854, 133, 196, 102);
        }
        view.ui.anchored = false;
        view.render("large-details-660-win", 660, 570, dark, dpi, text);
        require(view.host.scene.right_pane && view.widget("network.check").right_pane,
            "large text preserves the expanded detail column at the split threshold");
        view.ui.advanced_network = false;
        view.ui.page = Page::settings;
        for (int i = 0; i != 3; ++i) {
            view.ui.settings_tab = i;
            view.render("large-settings-" + std::to_string(i), 460, 416, dark, dpi, text);
        }
        view.ui.page = Page::connection;
        view.ui.tool = "help";
        view.render("large-help-400", 400, 520, dark, dpi, text);
        view.ui.tool = "about";
        view.render("large-about-340", 340, 440, dark, dpi, text);
        view.render("large-about-264", 264, 0, dark, dpi, text);
    }
}

void max_text(View& view) {
    auto& ui = view.ui;
    ui = {};
    ui.compact = ui.anchored = true;
    const auto render = [&](std::string name, float width, float height) {
        view.render("max-" + name, width, height, false, 192, 2);
    };
    render("home-300", 300, 0);
    ui.advanced_network = true;
    render("network-300", 300, 480);
    const auto fits_line = [&](const char* id) {
        const auto& w = view.widget(id);
        return w.rect.bottom - w.rect.top <= std::ceil(view.canvas.line_height(w.style)) + 1;
    };
    require(fits_line("network.environment.authorization"),"full authorization text stays on one line at twice normal size");
    ui.detail_station = 1;
    render("campus-300", 300, 540);
    require(fits_line("network.environment.campusService"),"campus time and result fit without a trailing single character");
    ui.detail_station = 2;
    render("internet-300", 300, 540);
    ui.advanced_network = false;
    ui.page = Page::records;
    render("incidents-300", 300, 480);
    const auto signal = view.widget("home.signal").rect;
    for (const auto* label : {"records.axis.start","records.axis.end"}) {
        const auto& r = view.widget(label).rect;
        require(r.top >= signal.top + 26 && r.bottom <= view.widget("records.filter").rect.top,
            "the enlarged axis labels clear the timeline and its filter");
    }
    ui.anchored = false;
    ui.page = Page::settings;
    for (int i = 0; i < 3; ++i) {
        ui.settings_tab = i;
        render("settings-" + std::to_string(i), 460, 416);
    }
    ui.page = Page::connection;
    ui.tool = "help";
    render("help-400", 400, 660);
    ui.tool = "about";
    render("about-264", 264, 0);
}

void split_layout(View& view) {
    auto& ui = view.ui;
    auto& scene = view.host.scene;
    ui.page = Page::records;
    ui.history_filter = HistoryFilter::samples;
    ui.history_limit = 24;
    ui.advanced_network = false;
    ui.anchored = false;
    view.render("split-single-659", 659, 380);
    require(!scene.right_pane && !scene.find("network.check"), "659 DIP single list");
    view.render("split-660", 660, 380);
    require(scene.right_pane && view.widget("network.check").right_pane &&
            !view.widget("records.filter").right_pane, "660 DIP split panes");
    const auto header = scene.visible_rect(view.widget("status.headline"));
    const auto right = scene.visible_rect(view.widget("network.check"));
    scene.layers.front().scroll = 125;
    scene.clamp_scroll(0);
    const float left_offset = scene.layers.front().scroll;
    const auto left = scene.visible_rect(view.widget("records.filter"));
    require(left_offset > 0 && scene.visible_rect(view.widget("network.check")).top == right.top, "independent left scroll");
    scene.right_pane->scroll = 120;
    scene.clamp_scroll(0);
    require(scene.right_pane->scroll > 0 && scene.visible_rect(view.widget("records.filter")).top == left.top &&
        scene.visible_rect(view.widget("status.headline")).top == header.top, "independent right scroll");
    inspect_tree(view.host);
    view.layout(659, 380);
    require(!scene.right_pane && scene.layers.front().scroll == left_offset, "single list keeps left scroll");
    view.layout(780, 380);
    require(scene.right_pane && scene.layers.front().scroll == left_offset && scene.right_pane->scroll > 0,
        "dual lists restore both scrolls");
    view.render("split-780", 780, 380, true);
    ui.page = Page::connection;
    view.layout(780, 380);
    require(!scene.right_pane && !scene.find("records.filter") && !scene.find("network.check"), "no vacant pane");
}

void short_windows(View& view) {
    auto& ui = view.ui;
    const auto& scene = view.host.scene;
    ui = {};
    ui.compact = true;
    ui.anchored = false;
    for (int width : {660, 780}) {
        const auto w = static_cast<float>(width);
        const auto label = std::to_string(width);
        ui.page = Page::connection;
        ui.advanced_network = false;
        view.render("wide-home-" + label, w, 144);
        for (int height : {144, 180, 220}) {
            const auto h = static_cast<float>(height);
            ui.page = Page::records;
            ui.advanced_network = false;
            ui.history_scroll = ui.details_scroll = 0;
            view.render("wide-history-" + label + "-" + std::to_string(height), w, h);
            const auto& signal = view.widget("home.signal");
            require(signal.rect.left == 0 && signal.rect.right == w && (!scene.right_pane || !signal.scrolls),
                "full-width timeline above both columns");
            require(scene.find("records.filter") && bool(scene.find("network.check")) == scene.right_pane.has_value(),
                "the active history view takes precedence while only one column fits");
            for (const auto* key : {"home.autoLogin", "home.refresh", "compact.more", "compact.close"}) {
                const auto& control = view.widget(key);
                const auto rect = scene.visible_rect(control);
                const auto clip = scene.viewport(control);
                require(!control.scrolls || (clip.left <= rect.left && rect.right <= clip.right),
                    std::string("upper control fits pane ") + key);
                require(!control.enabled || scene.hit((rect.left + rect.right) / 2, (rect.top + rect.bottom) / 2) == &control,
                    std::string("visible control reached ") + key);
            }
            ui.page = Page::connection;
            ui.advanced_network = true;
            ui.detail_station = 2;
            view.render("wide-details-" + label + "-" + std::to_string(height), w, h);
            view.widget("network.check");
            require(bool(scene.find("records.filter")) == scene.right_pane.has_value(),
                "the active network panel takes precedence while only one column fits");
            ui.advanced_network = false;
            view.layout(w, h);
            require(!scene.right_pane && !scene.find("records.filter") && !scene.find("network.check"),
                "collapse removes obsolete controls");
        }
    }
}

void launch_modes() {
    stage = "launch mode flags";
    const auto portable = parse_launch_options({L"--portable"});
    require(portable.error.empty() && portable.portable && !portable.observe_only && !portable.offline_smoke,
        "portable does not isolate services");
    const auto observe = parse_launch_options({L"--observe-only"});
    require(observe.error.empty() && observe.observe_only && !observe.offline_smoke, "read-only is distinct from offline");
    const std::vector<std::wstring> offline{L"--offline-smoke", L"--smoke-output", L"C:/fixture/example.json"};
    const auto smoke = parse_launch_options(offline);
    require(smoke.error.empty() && smoke.offline_smoke && !smoke.portable && !smoke.observe_only, "offline smoke parser");
    for (const auto* conflicting : {L"--observe-only", L"--background", L"--offline-smoke"}) {
        auto args = offline;
        args.emplace_back(conflicting);
        require(!parse_launch_options(args).error.empty(), "conflicting modes rejected before service creation");
    }
}

void observe_only(View& view, Services& services) {
    auto& app = view.context.app;
    view.render("readonly-home-300", 300, 0);
    require(!view.widget("home.autoLogin").enabled && !app.snapshot().has_saved,
        "read-only has no saved login and no writable toggle");
    view.ui.page = Page::settings;
    view.ui.anchored = false;
    view.ui.settings_tab = 1;
    view.render("readonly-probe-460", 460, 416);
    set_settings_menu_selection(2);
    view.click("probe.mode");
    require(app.settings().probe == ProbeMode::complete, "session-only complete mode");
    view.ui.settings_tab = 2;
    view.layout(460, 416);
    view.widget("appearance").step(-1);
    view.render("readonly-general-460", 460, 416, true);
    require(app.settings().appearance == Appearance::dark && !view.widget("settings.launch").enabled &&
        !app.set_launch(true) && !app.set_mode(MonitoringMode::recover), "session-only appearance and locked settings");
    const int before = services.probes, system_before = services.system_probes;
    app.check();
    await_report(app, services, ProbeMode::complete);
    require(services.probes == before + 1 && services.system_probes == system_before + 1,
        "read-only uses both isolated probe paths");
}

void run(HWND window, IWICImagingFactory* factory, const fs::path& output, Scenario scenario) {
    auto services = std::make_unique<Services>(scenario);
    auto* fake = services.get();
    if (scenario == Scenario::galleryGuard) prepare_guard_gallery(*fake);
    const auto initial_files = scenario == Scenario::readOnly ? fake->files : decltype(fake->files){};
    AppController app(window, scenario == Scenario::readOnly ? RuntimeMode::observeOnly : RuntimeMode::normal, std::move(services));
    app.start();
    require(app.offline_smoke(), "in-memory services only");
    if (app.snapshot().has_saved || scenario == Scenario::readOnly)
        require(!app.should_start_tutorial(), "no first-run guide on an existing profile or read-only launch");
    if (scenario != Scenario::intro && scenario != Scenario::timeline &&
        scenario != Scenario::historyMidnight && scenario != Scenario::longUnknown) {
        app.check();
        await_report(app, *fake, ProbeMode::quick);
    }
    View view(app, window, factory, output);
    switch (scenario) {
        case Scenario::gallerySettings:
            emit_settings_gallery(view, *fake);
            break;
        case Scenario::galleryGuard:
            emit_settings_menus(view, *fake);
            emit_guard_gallery(view, *fake);
            break;
        case Scenario::galleryProxy:
            emit_proxy_gallery(view);
            break;
        case Scenario::gallerySupport:
            emit_support_gallery(view, *fake);
            break;
        case Scenario::daily:
            compact_comparison_checks(view);
            compact_install_checks(view);
            home(view);
            compact_home_checks(view);
            history(view, *fake);
            details(view, *fake);
            settings(view);
            support(view);
            compact_guide_checks(view, *fake);
            short_windows(view);
            matrix(view);
            max_text(view);
            cancellation(view, *fake, false);
            stale_confirmations(view, *fake);
            break;
        case Scenario::cancelEscape:
            cancellation(view, *fake, true);
            break;
        case Scenario::timeline:
            timeline(view, *fake);
            compact_history_checks(view, *fake);
            break;
        case Scenario::historyMidnight:
            compact_history_midnight(view);
            break;
        case Scenario::sites:
            website_details(view, *fake);
            break;
        case Scenario::intro:
            first_run(view, *fake);
            break;
        case Scenario::enrollSaved:
        case Scenario::enrollSettings:
        case Scenario::enroll: {
            stage = "first Wi-Fi login";
            if (scenario == Scenario::enroll) {
                view.render("first-portal-300", 300, 0);
                view.click("home.action.loginForm");
                app.set_draft("fixture", "isolated");
                view.render("first-login-300", 300, 0);
                view.render("first-login-dark-300", 300, 0, true, 192, 1.25f);
                view.layout(300, 560);
                view.widget("account.loginOnce");
                view.click("account.loginRemember");
            } else {
                if (scenario == Scenario::enrollSettings) app.set_draft("fixture", "isolated");
                else {
                    view.render("first-saved-300", 300, 0);
                    view.widget("home.action.loginRemember");
                }
                view.ui.tool = "settings";
                view.ui.page = Page::settings;
                view.ui.anchored = false;
                view.render(scenario == Scenario::enrollSettings ? "first-settings" : "first-saved-settings", 460, 660);
                view.click(scenario == Scenario::enrollSettings ? "account.loginRemember" : "settings.guard.remember");
            }
            wifiruntime::wait_for([&] { app.on_changed(); return app.snapshot().remembered && !app.snapshot().busy; });
            const auto result = app.snapshot();
            require(fake->submitted && result.remembered && result.has_saved == (scenario == Scenario::enrollSaved) && !fake->save_attempts &&
                    fake->files.count(L"network-memory.json") && result.mode == MonitoringMode::manual,
                    "first login enrolls the Wi-Fi without storing a password or changing automatic login");
            break;
        }
        case Scenario::setupSave:
        case Scenario::setupEnable:
            compact_setup_checks(view, *fake, scenario == Scenario::setupEnable);
            break;
        case Scenario::preferences:
            compact_settings_checks(view, *fake);
            break;
        case Scenario::unreadableAccount:
            compact_unreadable_account_checks(view, *fake);
            break;
        case Scenario::timeout:
            view.render("timeout-home-300", 300, 0);
            popup_frames(view, false, false);
            require(!app.snapshot().last_report->online(), "both probes failed");
            break;
        case Scenario::dual:
            view.render("dual-home-300", 300, 0);
            view.ui.advanced_network = true;
            view.ui.detail_station = 2;
            view.render("dual-internet-360", 360, 0);
            view.ui.advanced_network = false;
            view.ui.detail_station = 0;
            view.ui.page = Page::records;
            view.ui.anchored = false;
            view.render("dual-details-680-win-dark", 680, 540, true);
            view.widget("network.environment.systemPrimary");
            view.widget("network.environment.authenticationTarget");
            require(!view.host.scene.find("network.verify") && !view.host.scene.find("network.comparison.same") &&
                view.host.scene.find("network.comparison.physical.microsoft") &&
                view.widget("network.environment.proxy").text == T("compact.station.tunnel"),
                "two adapters and a tunnel keep their independent results and hide unavailable verification");
            split_layout(view);
            compact_dual_observations(view);
            break;
        case Scenario::longName: {
            for (float dpi : {96.f, 120.f, 144.f, 168.f, 192.f}) {
                view.render("longname-home-360-large-dark", 360, 0, true, dpi, 1.5f);
                const auto& subtitle = view.widget("home.networkName");
                const auto h = view.canvas.line_height(TextStyle::caption);
                require(subtitle.name.size() > 25 && compact_tooltip_text(subtitle) == subtitle.name &&
                        subtitle.name == view.ui.home_presentation->network &&
                        subtitle.rect.bottom - subtitle.rect.top <= 2 * h + .5f &&
                        subtitle.rect.bottom - subtitle.rect.top > h &&
                        (subtitle.name == subtitle.text || subtitle.text.ends_with(L"\u2026")),
                        "two-line network subtitle retains complete accessible and hover names");
            }
            view.render("contrast-home-360", 360, 0, false, 192, 1, true);
            break;
        }
        case Scenario::readOnly:
            observe_only(view, *fake);
            break;
        case Scenario::longFailure:
            view.render("longname-timeout-300-large", 300, 0, false, 192, 1.5f);
            require(!app.snapshot().last_report->online(), "long-name failed probes");
            break;
        case Scenario::longUnknown:
            view.render("longname-unknown-300-large", 300, 0, false, 192, 1.5f);
            require(!app.snapshot().last_report, "long-name before the first check");
            break;
    }
    app.shutdown();
    if (scenario == Scenario::readOnly)
        require(fake->files == initial_files && !fake->credential_reads && !fake->save_attempts && !fake->erase_attempts &&
            !fake->launch_attempts, "read-only never uses credentials or persists settings, logs or startup changes");
    const auto& evidence = fake->evidence();
    require(!evidence.formal_services_created && !evidence.production_storage_accesses && !evidence.vault_accesses &&
        !evidence.network_calls && !evidence.watchers_started && !evidence.autostart_writes && !evidence.wifi_calls &&
        evidence.fake_auth_submissions == (first_login(scenario) ? 1 : 0) &&
        !evidence.fake_wifi_calls, "only the explicit first login can reach the fake authentication service");
}
}  // namespace

int wmain(int argc, wchar_t** argv) {
    fs::path output;
    if (argc == 3 && std::wstring_view(argv[1]) == L"--screenshots") {
        output = argv[2];
        std::error_code error;
        if (!output.is_absolute() || !fs::create_directory(output, error)) {
            std::fputs("Use a new absolute screenshot directory with an existing parent.\n", stderr);
            return 2;
        }
    } else if (argc != 1) return 2;
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 3;
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, L"STATIC", L"Synthetic view", WS_POPUP,
        0, 0, 1400, 1600, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    int result = 0;
    try {
        require(window != nullptr, "hidden test window");
        ComPtr<IWICImagingFactory> factory;
        checked(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)), "WIC factory");
        launch_modes();
        const auto attempt = [&](Scenario scenario) {
            try {
                run(window, factory.Get(), output, scenario);
            } catch (const std::exception& error) {
                std::fprintf(stderr, "FAIL scenario %d: %s\n", static_cast<int>(scenario), error.what());
                result = 1;
            }
        };
        for (auto scenario : {Scenario::readOnly, Scenario::longFailure, Scenario::longUnknown,
            Scenario::daily, Scenario::intro, Scenario::timeout, Scenario::dual, Scenario::longName, Scenario::timeline,
            Scenario::sites, Scenario::enroll, Scenario::enrollSettings, Scenario::enrollSaved, Scenario::setupSave, Scenario::setupEnable, Scenario::preferences, Scenario::historyMidnight,
            Scenario::cancelEscape, Scenario::unreadableAccount})
            attempt(scenario);
        if (!output.empty())
            for (const auto scenario : {Scenario::gallerySettings, Scenario::galleryGuard, Scenario::galleryProxy, Scenario::gallerySupport})
                attempt(scenario);
        std::printf("Compact views: %d checks, %d isolated Direct2D frames.\n", checks, frames);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "FAIL: %s\n", error.what());
        result = 1;
    }
    if (window) DestroyWindow(window);
    CoUninitialize();
    return result;
}
#endif
