#include "offline_smoke.hpp"
#include "shared_tokens.hpp"
#include "controller.hpp"
#include "szu/json.hpp"
#include <algorithm>
#include <cmath>
namespace szu::app {
namespace {
bool save_tray_trace(const std::wstring& prefix, const SmokeTrayTrace& trace) {
    const auto save = [](const std::wstring& name, const void* data, std::size_t size) {
        if (!size || size > kSmokeBitmapBudgetBytes) return false;
        HANDLE handle = CreateFileW(name.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool ok = WriteFile(handle, data, static_cast<DWORD>(size), &written, nullptr) &&
                        written == size && FlushFileBuffers(handle);
        CloseHandle(handle);
        return ok;
    };
    auto output = json::Value::object();
    output.set("renderer", json::Value::string("win32-layered-window"));
    output.set("clock", json::Value::string("controlled-WM_TIMER"));
    output.set("maskedBeforeShow", json::Value::boolean(trace.masked_before_show));
    output.set("showWindow", json::Value::number(trace.shows));
    output.set("showPosition", json::Value::number(trace.positions));
    output.set("sizeMessages", json::Value::number(trace.sizes));
    auto handoff = json::Value::array();
    for (const auto& frame : trace.handoff) {
        auto item = json::Value::object();
        item.set("timeMs", json::Value::number(frame.elapsed_ms));
        item.set("layerAlpha", json::Value::number(frame.layer_alpha));
        item.set("hostMasked", json::Value::boolean(frame.host_masked));
        handoff.push(std::move(item));
    }
    output.set("handoff", std::move(handoff));
    auto samples = json::Value::array();
    std::size_t total = 0;
    unsigned index = 0;
    if (trace.samples.size() > 32) return false;
    for (const auto& s : trace.samples) {
        auto item = json::Value::object();
        item.set("step", json::Value::string(s.step));
        item.set("timeMs", json::Value::number(s.elapsed_ms));
        item.set("expansion", json::Value::number(s.expansion));
        item.set("visible", json::Value::boolean(s.visible));
        item.set("opening", json::Value::boolean(s.opening));
        item.set("animating", json::Value::boolean(s.running));
        item.set("layered", json::Value::boolean(s.layered));
        item.set("alpha", json::Value::number(s.alpha));
        item.set("layerAlpha", json::Value::number(s.layer_alpha));
        item.set("width", json::Value::number(s.width));
        item.set("height", json::Value::number(s.height));
        item.set("clipWidth", json::Value::number(s.clip_width));
        item.set("clipHeight", json::Value::number(s.clip_height));
        const auto& layer = s.layer;
        if (!layer.bmp.empty()) {
            const auto size = layer.bmp.size();
            if (size > kSmokeBitmapBudgetBytes - total || !layer.width || !layer.height ||
                size != kSmokeBitmapHeaderBytes + 4ULL * layer.width * layer.height) return false;
            const auto path = prefix + L"tray-" + std::to_wstring(++index) + L".bmp";
            if (!save(path, layer.bmp.data(), size)) return false;
            item.set("file", json::Value::string(win::narrow(path.substr(path.find_last_of(L"\\") + 1))));
            item.set("layerWidth", json::Value::number(layer.width));
            item.set("layerHeight", json::Value::number(layer.height));
            item.set("nonTransparentPixels", json::Value::number(layer.ink));
            total += size;
        }
        samples.push(std::move(item));
    }
    output.set("samples", std::move(samples));
    output.set("passed", json::Value::boolean(trace.completed));
    const auto data = json::serialize(output, true);
    return save(prefix + L"tray.json", data.data(), data.size()) && trace.completed;
}
}
SmokeReceipt::SmokeReceipt(const std::wstring& path) {
    // Atomic create-new rejects existing formal files and avoids a check/truncate race.
    if (!absolute_receipt_path(path)) { error_ = "invalidReceiptPath"; return; }
    const std::wstring root = path.substr(0, 2) + L"\\";
    const UINT drive = GetDriveTypeW(root.c_str());
    if (drive != DRIVE_FIXED && drive != DRIVE_REMOVABLE && drive != DRIVE_RAMDISK) { error_ = "nonLocalDrive"; return; }
    std::vector<wchar_t> buffer(32768, L'\0');
    const DWORD length = GetFullPathNameW(path.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
    if (!length || length >= buffer.size()) { error_ = "canonicalizationFailed"; return; }
    std::wstring normalized(buffer.data(), length);
    std::replace(normalized.begin(), normalized.end(), L'/', L'\\');
    if (!absolute_receipt_path(normalized)) { error_ = "invalidReceiptPath"; return; }
    // Open each parent without following that component's reparse point. Earlier parents
    // stay pinned without FILE_SHARE_DELETE, so they cannot be renamed/replaced between checks.
    std::size_t boundary = 2;
    while (boundary != std::wstring::npos) {
        const std::wstring parent = boundary == 2 ? normalized.substr(0, 3) : normalized.substr(0, boundary);
        if (parents_.size() >= 128) { error_ = "tooManyParents"; return; }
        HANDLE folder = CreateFileW(parent.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                   FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (folder == INVALID_HANDLE_VALUE) { error_ = "parentPathUnusable"; return; }
        parents_.push_back(folder);
        BY_HANDLE_FILE_INFORMATION info{};
        if (!GetFileInformationByHandle(folder, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) { error_ = "parentPathUnusable"; return; }
        if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) { error_ = "reparseParent"; return; }
        boundary = normalized.find(L'\\', boundary + 1);
    }
    file_ = CreateFileW(normalized.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (!valid()) error_ = "receiptExistsOrUnwritable";
    else frame_prefix_ = normalized + L".ui-";
}
SmokeReceipt::~SmokeReceipt() { if (valid()) CloseHandle(file_); for (HANDLE parent : parents_) CloseHandle(parent); }
bool SmokeReceipt::finish(const SmokeResult& r, const RuntimeEvidence* e) {
    if (!valid()) return false;
    const auto count = [](const std::atomic<int>& v) { return static_cast<double>(v.load()); };
    const bool isolated = e && e->formal_services_created == 0 && e->production_storage_accesses == 0 && e->vault_accesses == 0 &&
        e->network_calls == 0 && e->wifi_calls == 0 && e->watchers_started == 0 && e->autostart_writes == 0;
    const bool passed = r.failure.empty() && isolated && r.window_created && r.canvas_initialized && r.clean_shutdown &&
        r.fake_auth_passed && e->fake_auth_submissions == 1 && e->fake_probe_calls > 0 &&
        r.native_painted_pages.size() == 5 && r.render_frames >= 5 && r.scene_widgets > 0 && r.interaction_checks >= 30 &&
        r.press_cycles == 200 && r.tools_checked == 3 && r.native_edits >= 6 && r.checked_layouts == static_cast<int>(kSmokeFrameLabels.size()) &&
        r.window_presentations_checked == 6 && r.hidden_frames_prepared >= 4 &&
        r.background_change_messages == 40 && r.background_change_rebuilds == 0 &&
        r.background_model_updates == 4 && r.background_latest_presentations == 4 &&
        r.background_uia_blocks == 4 && r.background_uia_visible_invocations == 4;
    json::Value root = json::Value::object();
    root.set("schemaVersion", json::Value::number(3)); root.set("version", json::Value::string(kVersion));
    root.set("build", json::Value::string(kBuild)); root.set("mode", json::Value::string("offlineSmoke"));
    root.set("passed", json::Value::boolean(passed));
    root.set("failure", json::Value::string(r.failure.empty() && !passed ? "receiptChecksIncomplete" : r.failure));
    json::Value pages = json::Value::array();
    for (const auto& page : r.native_painted_pages) pages.push(json::Value::string(page));
    root.set("nativePaintedPages", std::move(pages)); root.set("fakeAuthPassed", json::Value::boolean(r.fake_auth_passed));
    root.set("formalServicesCreated", json::Value::number(e ? count(e->formal_services_created) : 0));
    json::Value c = json::Value::object();
    c.set("windowCreated", json::Value::boolean(r.window_created)); c.set("canvasInitialized", json::Value::boolean(r.canvas_initialized));
    c.set("cleanShutdown", json::Value::boolean(r.clean_shutdown)); c.set("renderFrames", json::Value::number(r.render_frames));
    c.set("sceneWidgets", json::Value::number(r.scene_widgets));
    c.set("checkedLayouts", json::Value::number(r.checked_layouts));
    c.set("nativeEditChecks", json::Value::number(r.native_edits));
    c.set("toolWindowsChecked", json::Value::number(r.tools_checked));
    c.set("interactionChecks", json::Value::number(r.interaction_checks));
    c.set("pressCycles", json::Value::number(r.press_cycles));
    c.set("windowPresentationsChecked", json::Value::number(r.window_presentations_checked));
    c.set("hiddenFramesPrepared", json::Value::number(r.hidden_frames_prepared));
    c.set("backgroundChangeMessages", json::Value::number(r.background_change_messages));
    c.set("backgroundChangeRebuilds", json::Value::number(r.background_change_rebuilds));
    c.set("backgroundModelUpdates", json::Value::number(r.background_model_updates));
    c.set("backgroundLatestPresentations", json::Value::number(r.background_latest_presentations));
    c.set("backgroundUiaBlocks", json::Value::number(r.background_uia_blocks));
    c.set("backgroundUiaVisibleInvocations", json::Value::number(r.background_uia_visible_invocations));
    c.set("fakeProbeCalls", json::Value::number(e ? count(e->fake_probe_calls) : 0));
    c.set("fakeAuthSubmissions", json::Value::number(e ? count(e->fake_auth_submissions) : 0)); root.set("checks", std::move(c));
    json::Value i = json::Value::object(); i.set("passed", json::Value::boolean(isolated));
    i.set("productionStorageAccesses", json::Value::number(e ? count(e->production_storage_accesses) : 0));
    i.set("vaultAccesses", json::Value::number(e ? count(e->vault_accesses) : 0)); i.set("networkCalls", json::Value::number(e ? count(e->network_calls) : 0));
    i.set("wifiCalls", json::Value::number(e ? count(e->wifi_calls) : 0));
    i.set("watchersStarted", json::Value::number(e ? count(e->watchers_started) : 0));
    i.set("autostartWrites", json::Value::number(e ? count(e->autostart_writes) : 0)); root.set("isolation", std::move(i));
    json::Value visual = json::Value::object(), frames = json::Value::array();
    std::size_t total = 0, index = 0;
    for (const auto& frame : r.visual_frames) {
        if (index >= kSmokeFrameLabels.size() || frame.page != kSmokeFrameLabels[index] ||
            frame.width < 64 || frame.height < 64 || frame.width > 2048 || frame.height > 2048 ||
            frame.ink < 16 || frame.ink >= frame.width * frame.height) break;
        const auto size = kSmokeBitmapHeaderBytes + 4ULL * frame.width * frame.height;
        if (size != frame.bmp.size() || size > kSmokeBitmapBudgetBytes - total ||
            frame.bmp[0] != 'B' || frame.bmp[1] != 'M') break;
        const auto path = frame_prefix_ + win::widen(frame.page) + L".bmp";
        HANDLE image = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (image == INVALID_HANDLE_VALUE) break;
        DWORD bytes = 0;
        const bool saved = WriteFile(image, frame.bmp.data(), static_cast<DWORD>(size), &bytes, nullptr) &&
                           bytes == size && FlushFileBuffers(image);
        CloseHandle(image);
        if (!saved) break;
        json::Value item = json::Value::object();
        item.set("page", json::Value::string(frame.page));
        item.set("file", json::Value::string(win::narrow(path.substr(path.find_last_of(L"\\") + 1))));
        item.set("width", json::Value::number(frame.width));
        item.set("height", json::Value::number(frame.height));
        item.set("dpi", json::Value::number(frame.dpi));
        item.set("dark", json::Value::boolean(frame.dark));
        item.set("textScale", json::Value::number(frame.text_scale));
        item.set("bytes", json::Value::number(bytes));
        item.set("inkPixels", json::Value::number(frame.ink));
        frames.push(std::move(item));
        total += size;
        ++index;
    }
    const bool visual_passed = index == kSmokeFrameLabels.size() && index == r.visual_frames.size();
    visual.set("available", json::Value::boolean(visual_passed));
    visual.set("expectedFrames", json::Value::number(static_cast<double>(kSmokeFrameLabels.size())));
    visual.set("renderer", json::Value::string("direct2d-wic"));
    visual.set("frames", std::move(frames));
    if (!visual_passed && r.failure.empty()) root.set("failure", json::Value::string("compactFramesIncomplete"));
    root.set("visualQA", std::move(visual));
    const bool tray_ok = !r.tray_trace.requested || (isolated && save_tray_trace(frame_prefix_, r.tray_trace));
    if (!tray_ok && r.failure.empty()) root.set("failure", json::Value::string("trayTraceIncomplete"));
    root.set("passed", json::Value::boolean(passed && visual_passed && tray_ok));
    auto data = json::serialize(root, true);
    if (data.size() > 16384) data = json::serialize(root, false);
    DWORD written = 0;
    const bool written_ok = data.size() <= 16384 && WriteFile(file_, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
        written == data.size() && FlushFileBuffers(file_);
    return written_ok && passed && visual_passed && tray_ok;
}
}  // namespace szu::app
